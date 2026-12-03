#include "api/share.h"

#include <algorithm>
#include <cctype>
#include <format>

#include "core/strings.h"
#include "media/artwork.h"

namespace eos::api {
namespace {

std::string first_token(std::string_view v) {
  auto comma = v.find(',');
  return trim(v.substr(0, comma));
}

// Host names and ports only: no path, no spaces, nothing to break out of a URL.
bool plausible_host(std::string_view h) {
  if (h.empty() || h.size() > 255) return false;
  for (unsigned char ch : h)
    if (!(std::isalnum(ch) || ch == '.' || ch == '-' || ch == ':' || ch == '[' || ch == ']')) return false;
  return true;
}

std::string html_escape(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char ch : s) {
    switch (ch) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      case '\'': out += "&#39;"; break;
      default: out += ch;
    }
  }
  return out;
}

std::string mmss(int64_t ms) {
  auto s = (ms + 500) / 1000;
  if (s >= 3600) return std::format("{}:{:02}:{:02}", s / 3600, s / 60 % 60, s % 60);
  return std::format("{}:{:02}", s / 60, s % 60);
}

void page_headers(Response& r) {
  r.headers.emplace_back("Cache-Control", "no-store");
  r.headers.emplace_back("Referrer-Policy", "no-referrer");
  r.headers.emplace_back("X-Robots-Tag", "noindex, nofollow");
  r.headers.emplace_back("X-Content-Type-Options", "nosniff");
}

Response not_found() {
  Response r;
  r.status = 404;
  r.content_type = "text/html; charset=utf-8";
  r.body =
      "<!DOCTYPE html><html lang=\"ja\"><head><meta charset=\"utf-8\">"
      "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
      "<title>見つかりません</title></head><body style=\"font-family:system-ui,sans-serif;"
      "text-align:center;padding:4em 1em;color:#555\"><p>このリンクは使えません。期限が切れたか、"
      "取り消された可能性があります。</p></body></html>";
  page_headers(r);
  return r;
}

struct PageTrack {
  std::string id, title, artist, album;
  int64_t duration_ms = 0;
};

std::vector<PageTrack> page_tracks(db::Connection& db, const std::string& share_id) {
  std::vector<PageTrack> out;
  auto st = db.prepare(
      "SELECT t.id, t.title, COALESCE(t.display_artist, ''), al.name, t.duration_ms "
      "FROM share_entry e JOIN track t ON t.id = e.track_id JOIN album al ON al.id = t.album_id "
      "WHERE e.share_id = ? AND t.missing = 0 ORDER BY e.position");
  st.bind(1, share_id);
  while (st.step()) out.push_back({st.text(0), st.text(1), st.text(2), st.text(3), st.int64(4)});
  return out;
}

std::string render_page(const ShareRow& s, const std::vector<PageTrack>& tracks) {
  const std::string base = "/share/" + s.id + "/";
  int64_t total = 0;
  for (const auto& t : tracks) total += t.duration_ms;
  const std::string heading = s.description.empty() ? "共有された曲" : s.description;

  std::string items;
  for (size_t i = 0; i < tracks.size(); ++i) {
    const auto& t = tracks[i];
    std::string sub = t.artist;
    if (!t.album.empty()) sub += (sub.empty() ? "" : " — ") + t.album;
    items += std::format(
        "<li><button type=\"button\" data-id=\"{}\"><span class=\"n\">{}</span>"
        "<span class=\"t\"><b>{}</b><small>{}</small></span><span class=\"d\">{}</span></button></li>\n",
        html_escape(t.id), i + 1, html_escape(t.title), html_escape(sub), mmss(t.duration_ms));
  }

  std::string expiry;
  if (s.expires) expiry = std::format("<p class=\"exp\" data-until=\"{}\"></p>", *s.expires);

  return std::format(R"(<!DOCTYPE html>
<html lang="ja">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta name="robots" content="noindex, nofollow">
<title>{0}</title>
<style>
:root {{ color-scheme: light dark; --fg: #1d1d1f; --muted: #6e6e73; --line: #e5e5ea; --bg: #fff; --hi: #eef3ff; --accent: #2f5bd3; }}
@media (prefers-color-scheme: dark) {{ :root {{ --fg: #f2f2f7; --muted: #a1a1a6; --line: #2c2c2e; --bg: #111113; --hi: #1c2540; --accent: #7aa2ff; }} }}
* {{ box-sizing: border-box; }}
body {{ margin: 0; font-family: system-ui, -apple-system, "Hiragino Sans", "Yu Gothic UI", sans-serif; color: var(--fg); background: var(--bg); }}
main {{ max-width: 760px; margin: 0 auto; padding: 24px 16px 48px; }}
header {{ display: flex; gap: 20px; align-items: flex-end; flex-wrap: wrap; }}
header img {{ width: 180px; height: 180px; object-fit: cover; border-radius: 8px; background: var(--line); }}
h1 {{ margin: 0 0 6px; font-size: 1.5rem; overflow-wrap: anywhere; }}
.meta, .exp {{ margin: 0; color: var(--muted); font-size: .9rem; }}
audio {{ width: 100%; margin: 20px 0 8px; }}
ol {{ list-style: none; margin: 0; padding: 0; }}
li button {{ all: unset; box-sizing: border-box; cursor: pointer; width: 100%; display: flex; align-items: center; gap: 12px; padding: 10px 8px; border-bottom: 1px solid var(--line); }}
li button:hover, li button:focus-visible {{ background: var(--hi); }}
li button[aria-current="true"] {{ background: var(--hi); }}
li button[aria-current="true"] b {{ color: var(--accent); }}
.n {{ width: 2em; text-align: right; color: var(--muted); font-variant-numeric: tabular-nums; }}
.t {{ flex: 1; min-width: 0; display: flex; flex-direction: column; }}
.t b, .t small {{ overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }}
.t b {{ font-weight: 600; }}
.t small {{ color: var(--muted); }}
.d {{ color: var(--muted); font-variant-numeric: tabular-nums; }}
</style>
</head>
<body>
<main>
<header>
<img id="cover" alt="" src="{1}{2}/cover?size=360">
<div><h1>{0}</h1><p class="meta">{3} 曲 · {4}</p>{5}</div>
</header>
<audio id="player" controls preload="none"></audio>
<ol id="list">
{6}</ol>
</main>
<script>
(() => {{
  const base = "{1}";
  const player = document.getElementById("player");
  const cover = document.getElementById("cover");
  const buttons = [...document.querySelectorAll("#list button")];
  let current = -1;
  function play(i) {{
    if (i < 0 || i >= buttons.length) return;
    if (current >= 0) buttons[current].removeAttribute("aria-current");
    current = i;
    const id = buttons[i].dataset.id;
    buttons[i].setAttribute("aria-current", "true");
    cover.src = base + id + "/cover?size=360";
    player.src = base + id + "/stream";
    player.play();
  }}
  cover.addEventListener("error", () => {{ cover.style.visibility = "hidden"; }});
  cover.addEventListener("load", () => {{ cover.style.visibility = "visible"; }});
  buttons.forEach((b, i) => b.addEventListener("click", () => play(i)));
  player.addEventListener("ended", () => play(current + 1));
  player.addEventListener("play", () => {{ if (current < 0) play(0); }});
  const exp = document.querySelector(".exp");
  if (exp) exp.textContent = new Date(Number(exp.dataset.until)).toLocaleString("ja-JP", {{ dateStyle: "long", timeStyle: "short" }}) + " まで";
}})();
</script>
</body>
</html>
)",
                     html_escape(heading), base, tracks.empty() ? std::string() : html_escape(tracks[0].id),
                     tracks.size(), mmss(total), expiry, items);
}

}  // namespace

std::string share_base_url(const Services& svc, const Request& req) {
  if (!svc.cfg.share_public_url.empty()) return svc.cfg.share_public_url;
  std::string proto = "http";
  std::string host = req.header("host").value_or("");
  if (svc.trusted_proxies.contains(req.peer_ip)) {
    if (auto p = req.header("x-forwarded-proto")) {
      auto v = to_lower_ascii(first_token(*p));
      if (v == "https" || v == "http") proto = v;
    }
    if (auto h = req.header("x-forwarded-host")) host = first_token(*h);
  }
  if (!plausible_host(host)) host = "localhost";
  return proto + "://" + host;
}

std::optional<ShareRow> load_share(db::Connection& db, const std::string& id) {
  auto st = db.prepare(
      "SELECT s.id, u.username, COALESCE(s.description, ''), s.owner_id, s.created_at, s.expires_at, "
      "s.last_visited_at, s.visit_count FROM share s JOIN user u ON u.id = s.owner_id WHERE s.id = ?");
  st.bind(1, id);
  if (!st.step()) return std::nullopt;
  return ShareRow{st.text(0),        st.text(1),        st.text(2),   st.int64(3),
                  st.int64(4),       st.opt_int64(5),   st.opt_int64(6), st.int64(7)};
}

std::vector<std::string> share_tracks(db::Connection& db, const std::string& share_id) {
  std::vector<std::string> out;
  auto st = db.prepare(
      "SELECT e.track_id FROM share_entry e JOIN track t ON t.id = e.track_id "
      "WHERE e.share_id = ? AND t.missing = 0 ORDER BY e.position");
  st.bind(1, share_id);
  while (st.step()) out.push_back(st.text(0));
  return out;
}

Response SharePage::handle(const Request& req) {
  if (!svc_.share_enabled()) return not_found();
  if (req.method != "GET" && req.method != "HEAD") return not_found();

  // /share/<id>[/<trackId>/(stream|cover)]
  std::vector<std::string> parts;
  std::string_view rest(req.path);
  if (!rest.starts_with("/share/")) return not_found();
  rest.remove_prefix(7);
  while (!rest.empty()) {
    auto slash = rest.find('/');
    auto part = rest.substr(0, slash);
    if (!part.empty()) parts.emplace_back(part);
    if (slash == std::string_view::npos) break;
    rest.remove_prefix(slash + 1);
  }
  if (parts.empty() || (parts.size() != 1 && parts.size() != 3)) return not_found();

  auto lease = svc_.reads.acquire();
  auto& db = *lease;
  auto share = load_share(db, parts[0]);
  if (!share || share->expired(db::now_ms())) return not_found();

  if (parts.size() == 1) {
    auto tracks = page_tracks(db, share->id);
    if (req.method == "GET") {
      try {
        svc_.writer.run([&](db::Connection& w) {
          w.run("UPDATE share SET visit_count = visit_count + 1, last_visited_at = ? WHERE id = ?", db::now_ms(),
                share->id);
        });
      } catch (const std::exception&) {
        // A visit that could not be counted still gets the page.
      }
    }
    Response r;
    r.content_type = "text/html; charset=utf-8";
    r.body = render_page(*share, tracks);
    page_headers(r);
    r.headers.emplace_back(
        "Content-Security-Policy",
        "default-src 'none'; img-src 'self'; media-src 'self'; style-src 'unsafe-inline'; "
        "script-src 'unsafe-inline'; base-uri 'none'; form-action 'none'; frame-ancestors 'none'");
    return r;
  }

  const auto& track_id = parts[1];
  if (!db.scalar_int(
          "SELECT 1 FROM share_entry e JOIN track t ON t.id = e.track_id "
          "WHERE e.share_id = ? AND e.track_id = ? AND t.missing = 0",
          share->id, track_id))
    return not_found();

  if (parts[2] == "stream") {
    auto file = media::track_file(db, track_id);
    if (!file) return not_found();
    auto type = db.scalar_text("SELECT content_type FROM track WHERE id = ?", track_id)
                    .value_or("application/octet-stream");
    auto r = file_response(req, *file, type);
    r.headers.emplace_back("Cache-Control", "no-store");
    r.headers.emplace_back("X-Robots-Tag", "noindex, nofollow");
    return r;
  }
  if (parts[2] == "cover") {
    int size = 360;  // also for a size that is not a number
    if (auto v = req.param("size"))
      if (auto n = parse_int(*v)) size = static_cast<int>(std::clamp<int64_t>(*n, 32, 1200));
    auto img = svc_.artwork.track(db, track_id, size);
    if (!img) return not_found();
    Response r;
    r.content_type = img->mime;
    r.body = std::move(img->data);
    r.headers.emplace_back("Cache-Control", "private, max-age=3600");
    return r;
  }
  return not_found();
}

}  // namespace eos::api
