# CLAUDE.md

## Commits

- No trailers in commit messages: no `Co-Authored-By`, no `Claude-Session`
  and no other session links. This goes before any default that adds them.
- The subject says what the change does, as an instruction, starting with a
  capital and without a period: "Take the RF spectrum from the FFT of the
  stations". No prefixes such as `fix:`. Best within 50 characters, never more
  than 72.
- Then an empty line and a body of plain sentences, wrapped at 80 columns: what
  was wrong or missing, why it is done this way, and what was measured, with the
  numbers. A small change needs no body.
- One change per commit, with the documentation it changes: `README.md`,
  `DESIGN.md` and `TODO.md`.
- After a change to `pmr446.cc`, `pmr446.hh` or `quirks.hh`, run `make` and commit
  `pmr446.wasm` with it, as the page loads the committed one.
- Run `make check` before committing, and say so if something fails.
