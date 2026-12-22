# AI Usage Statement

**Student:** Soumil Patria (`24115147`)  
**Policy note:** Replace each `(add unedited export / share link)` entry below with the complete, unedited conversation export file (saved in `ai_logs/`) or an accessible read-only share link before final submission.

## Conversations

| Date | Tool | Commits Covered | Topic | Log / Link |
| :--- | :--- | :--- | :--- | :--- |
| 2026-12-20 | Gemini | `5d930e0`–`bcee894` | Project roadmap, WSL2/Ubuntu setup, repo/CMake scaffolding, and API stubs | `(add unedited export / share link)` |
| 2026-12-22 | Gemini | `ff94a80`–`43637cc` | CI workflow, Phase 1 implementation (Slices 1–3: `mmap` chunks, UB-safe bump fast path, growth/spares/`max_capacity`, `mark`/`rewind`/`reset`), GCC/Clang conformance | `(add unedited export / share link)` |
| 2026-12-22 | Gemini | `0f31731`–`22d8550` | Phase 2a (`RA_CAP_PREFAULT`/`MLOCK`), Phase 2b (single-cache-line fast path), Phase 2c (`RA_CAP_HUGEPAGES`), regression CSVs, and standalone `tests/test_features.c` + CTest | `(add unedited export / share link)` |
| 2026-12-22 | Gemini | `aa047c4` + docs | B1–B7 benchmark suite, `mimalloc`/`jemalloc` baselines, B6 L2 set-coloring diagnosis (`tlb_probe`), Phase 1→2c ablation, `matplotlib` plots (`fig1`–`fig5`), and `DESIGN.md`/`README.md` | `(add unedited export / share link)` |

## Inline Code-Completion Tools

- None (update here if any inline editor autocomplete extension was enabled during development).

## Verification Notes

All code, conformance results (23/23 GCC + Clang, standard + ASan/UBSan), feature tests (`tests/test_features.c`), benchmark CSVs (`bench/results/`), and plots (`bench/plots/`) were executed and verified locally by the student.
