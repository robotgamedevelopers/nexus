# v1 parity fixture: PORTS row 47, one-symbol inline math

Row 47 (v1.0.58, PR #1206): "One-symbol inline math draws as its character anywhere in a text step."
v2 home: `app/window/transcript.cpp` `render_math_unicode` / `replace_math_spans`.
Done check (PORTS): `$a \leq b$` draws `a ≤ b`, not `≤q`, and `$\gets$` draws `←`.

Written from main `01058c7a` only, which says the same at release v1.0.80 (`6f6b54693`) (PR #1206 = merge `b1abb783a`, commits `4b04234f3`, `13c6ad2e2`); synthetic text.

## v1 source

- `src/chat_markdown.cpp:12-28` `latexSymbols`: a `$...$` whose whole body is exactly one of 17 names
  (`\to \rightarrow \leftarrow \gets \leftrightarrow \Rightarrow \times \le \leq \ge \geq \ne \neq \approx \pm \cdot
  \infty`) becomes that symbol; any other body (an unknown command, a formula, a symbol with an operand, a price) stays
  as written, dollars included. Exact match, so `\leq` is never read as `\le` + `q`.
- `src/chat_markdown.cpp:71-78`: run over a run's text from the run's last `$` when text merges into it ("anywhere in
  a text step", not only at its end); only when `merge && !preserveBreaks && role != Mono`: never code, never a
  person's bubble (`preserveBreaks`), never the unmerged source runs.
- `tests/window/test_chat_links.cpp:238-255` `latexSymbols()`: the v1 test; `drawn()` at :199-212.

## Layout

`cases.tsv`: `id, from_person, policy, check, v2_today`. Per case `cases/<id>.in` (the reply's markdown),
`<id>.v1` (what v1 draws: its `drawn()` paragraphs joined by a line feed), `<id>.want` (what the v2 test asserts).
Files are exact bytes, no trailing newline added.

- `check=exact`: drawn text == `.want`. `check=contains`: every `.want` line is in the drawn text, `!x` lines are not;
  used where v1's output also strips markup another row owns (`**`, backticks, fences), so only the math is judged.
- `policy=parity`: `.want` is v1's behaviour. `policy=v2-done-check`: v1 keeps a formula as written (`.v1`), but the
  PORTS done check asks v2 to draw `$a \leq b$` as `a ≤ b`, so `.want` follows the done check (decision below).
- `v2_today`: the result at `2542e007f`, from reading `transcript.cpp:171-211, 470-511, 513-599` (not run: no builds).

## Cases (19)

| id | source | v1 draws | v2 today |
|---|---|---|---|
| 01-arrow-chain | test :241 | `Frontier → Heavy → Pro → Flash.` | pass |
| 02-every-symbol | test :243 | all 17 symbols | fail: `≥ts ≤q ≥q ≠q` |
| 03-leq-alone | :13-17 (exact match) | `≤` | fail: `≤q` |
| 04-geq-alone | :13-17 | `≥` | fail: `≥q` |
| 05-neq-alone | :13-17 | `≠` | fail: `≠q` |
| 06-gets-alone | :15 + done check | `←` | fail: `≥ts` (`\ge` eats `\gets`) |
| 07-in-strong | test :245 | `fast → slow` | pass (contains) |
| 08-currency | test :246 | unchanged | pass |
| 09-currency-then-symbol | :18-27 (a `$5`'s dollar does not swallow the next math) | `Costs $5, then → done` | pass |
| 10-inline-code | test :247, :78 (Mono) | `$\to$` kept | pass (contains) |
| 11-fenced-code | test :248 | `a $\to$ b` kept | pass (contains) |
| 12-unknown-command | test :249, :21-26 | `$\foo$` kept with dollars | fail: `\foo` |
| 13-person-bubble | test :251, :78 (preserveBreaks) | `a $\to$ b` as typed | fail: `a → b` |
| 14-list-item | :71-78 (any text step) | `Frontier → Heavy` | pass |
| 15-heading | :71-78 | `Plan → done` | pass |
| 16-quote | :71-78 | `a → b` | pass |
| 17-formula-leq | done check (v1: test :249 keeps formulas) | `$a \leq b$`; want `a ≤ b` | fail: `a ≤q b` |
| 18-formula-to | test :249 `$x \to y$`; want per done check | `$x \to y$`; want `x → y` | pass |
| 19-symbol-then-operand | test :249 `$\to x$`; want per done check | `$\to x$`; want `→ x` | pass |

Cases 03-06, 09, 12 (`\foo` alone), 14-16 are derived from the `latexSymbols` source lines (checked by a line-for-line
model of the function), not copied from the v1 test.

## Decision: formulas

v1 draws only a lone symbol and leaves `$x \to y$` as written; v2 renders whole inline formulas, and the row's done
check asks for that (`$a \leq b$` -> `a ≤ b`). The fixture keeps v1's answer in `.v1` and asserts v2's done check in
`.want` for formulas (17-19). For everything else the v1 behaviour is the bar: an unknown command keeps its dollars
(12), and a person's own bubble draws what was typed (13).
