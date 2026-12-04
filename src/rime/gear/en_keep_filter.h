//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2026-11-30 Moqi: keep meaningful English words visible while typing.
//
#ifndef RIME_EN_KEEP_FILTER_H_
#define RIME_EN_KEEP_FILTER_H_

#include <rime/filter.h>
#include <rime/processor.h>
#include <rime/translation.h>

namespace rime {

// Auto-space for raw (Enter) commits, under the same en_spacer switch as the
// candidate-side filter: a word missing from the English dictionary is
// committed raw and never meets a filter, so it would come out glued to the
// previous word. Plain Return on a pure-letter composition right after an
// English word commits " <input>".
class EnRawSpacerProcessor : public Processor {
 public:
  explicit EnRawSpacerProcessor(const Ticket& ticket);
  ProcessResult ProcessKeyEvent(const KeyEvent& key_event) override;
};

// Buffered head + lazy tail: lets the filter reorder the first N candidates
// without materializing the whole (potentially long) candidate stream.
class EnKeepTranslation : public Translation {
 public:
  EnKeepTranslation(an<Translation> translation, CandidateList&& head);
  bool Next() override;
  an<Candidate> Peek() override;

 protected:
  an<Translation> translation_;
  CandidateList head_;
  size_t cursor_ = 0;
};

// Leads with an English word while the user is spelling it, keeps the whole
// completion family on the first page, and keeps the leading word in front as
// the input grows (comfort -> comforta -> comfortable never flips back).
// Full-pinyin schema (rime_frost) only; see kFullPinyinSchema in the .cc.
//
// Why a filter (and not the product's post-pagination rerank): the daemon only
// ever receives one page of candidates, so an English word sitting at index 55
// is unreachable from there. This runs upstream of pagination.
//
// Gates (all must hold, otherwise the stream passes through untouched):
//   1. raw input is pure ASCII letters, length >= 2; for a two-letter input
//      only an exact dictionary word may lead ("je" must not let its
//      completion "jet" push 饥饿 off the page);
//   2. the input does not look like pinyin -- either the whole string or the
//      string minus a trailing run of consonants (initials / partial
//      zh/ch/sh) splits into complete syllables. Chinese input such as women /
//      song / the mid-syllable prefix "changsh" / the abbreviation "zaiwokl" is
//      never touched, which is also what keeps the deep scan off the Chinese
//      path. Capital letters skip this test: pinyin is typed lowercase, and
//      MOQ / SKU are otherwise indistinguishable from initials;
//   3. some candidate is an ASCII word having the input as a prefix (scanned
//      up to kScanCap deep).
//
// Language context (most recent word-like commit): after an English word the
// input is taken as English (whole page may be English). Otherwise -- the
// Chinese default -- two extra restraints hold: a half-typed syllable
// (3+ letters, "con" of cong) is Chinese, and at least two Chinese candidates
// stay on the page (English leads with at most page_size - 2 entries).
//
// Behaviour: every English match found in the scan leads (bounded by one
// page), the remaining candidates keep their relative order behind them. If
// the previous frame ended with an English word in front and it still matches,
// it stays in front.
class EnKeepFilter : public Filter {
 public:
  explicit EnKeepFilter(const Ticket& ticket);

  an<Translation> Apply(an<Translation> translation,
                        CandidateList* candidates) override;

  // Only the segment spanning the whole input: an English word always covers
  // the entire typed string, and skipping partial segments keeps the per-key
  // call count down (the engine evaluates many alternative segmentations).
  bool AppliesToSegment(Segment* segment) override;

  // True when s can be split entirely into pinyin syllables.
  static bool PinyinSegmentable(const string& s);

 protected:
  size_t PageSize() const;
  // Gate decision for the current raw input, memoized: the engine asks the
  // same input many times per keystroke (one per segmentation alternative),
  // and the DP was costing ~0.5ms/key on full-pinyin sentences before this.
  bool GateBlocks(const string& raw);

  // Prefix-stability state: the input and the leading English word of the
  // previous frame. Filter instances live per schema, so this persists across
  // keystrokes within a session.
  string last_input_;
  string last_leading_en_;

  // Gate memo.
  string memo_input_;
  bool memo_blocked_ = false;
  // "Scanned the whole window for this input and found no English word" --
  // lets the repeated segmentation passes skip the deep scan for the same
  // keystroke (mixed-pinyin input never has an English match).
  bool memo_no_match_ = false;
};

}  // namespace rime

#endif  // RIME_EN_KEEP_FILTER_H_
