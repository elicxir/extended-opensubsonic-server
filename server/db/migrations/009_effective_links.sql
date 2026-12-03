-- Views for reading links the way they count (design: 情報の出どころ), so that the rules
-- are written once. Writers and the export keep using the tables.
--
-- Two rules, by kind of link:
--   * one per owner (a track's arrangement; the people of an entity in a role): the rows
--     of the highest source win, and lower ones are shadowed.           -> *_eff
--   * many per owner (works of a track, virtual albums of a track, folders of an
--     album): every row counts unless a row for the same pair says excluded = 1 (a link
--     taken off by hand keeps its tag or estimate row and gets that row).  -> *_active
--
-- All of them keep `source`: add "source >= ?" to hide estimates. That gives the same
-- rows as taking the highest source among those from ? up, because the highest source of
-- all is from ? up whenever any row is.

DROP VIEW track_arrangement_eff;
CREATE VIEW track_arrangement_eff AS
SELECT ta.track_id, ta.arrangement_id, ta.source, ta.suggestion_id, ta.origin, ta.origin_ref
FROM track_arrangement ta
WHERE ta.source = (SELECT MAX(x.source) FROM track_arrangement x WHERE x.track_id = ta.track_id);

CREATE VIEW participant_eff AS
SELECT p.entity_type, p.entity_id, p.artist_id, p.role, p.sub_role, p.position, p.source, p.suggestion_id,
       p.origin, p.origin_ref
FROM participant p
WHERE p.source = (SELECT MAX(x.source) FROM participant x
                  WHERE x.entity_type = p.entity_type AND x.entity_id = p.entity_id AND x.role = p.role);

-- One row per source that links the pair: use DISTINCT or GROUP BY for one per pair.
CREATE VIEW track_title_active AS
SELECT tt.track_id, tt.title_id, tt.source, tt.suggestion_id, tt.origin, tt.origin_ref
FROM track_title tt
WHERE tt.excluded = 0 AND NOT EXISTS (
  SELECT 1 FROM track_title x WHERE x.track_id = tt.track_id AND x.title_id = tt.title_id AND x.excluded = 1);

CREATE VIEW album_track_active AS
SELECT at.album_id, at.track_id, at.disc_number, at.track_number, at.source, at.suggestion_id, at.origin,
       at.origin_ref
FROM album_track at
WHERE at.excluded = 0 AND NOT EXISTS (
  SELECT 1 FROM album_track x WHERE x.album_id = at.album_id AND x.track_id = at.track_id AND x.excluded = 1);

CREATE VIEW album_folder_active AS
SELECT af.album_id, af.folder_id, af.source, af.suggestion_id, af.origin, af.origin_ref
FROM album_folder af
WHERE af.excluded = 0 AND NOT EXISTS (
  SELECT 1 FROM album_folder x WHERE x.album_id = af.album_id AND x.folder_id = af.folder_id AND x.excluded = 1);
