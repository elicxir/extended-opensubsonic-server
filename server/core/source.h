#pragma once

namespace eos {

// Where a row came from (design: 情報の出どころ). When several sources say something
// about the same thing, the highest one wins. SQL text spells these as numbers.
inline constexpr int kSourceEstimate = 1;  // an accepted suggestion: a rule's or a tool's
inline constexpr int kSourceTag = 2;       // read from the files' tags by the scanner
inline constexpr int kSourceManual = 3;    // edited by hand

}  // namespace eos
