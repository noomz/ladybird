# FORMAT.md — SPEC.md encoding

Read by skills `spec`, `build`, `check`, `backprop`. SPEC.md at repo root ! follow this file.

## sections (fixed order, all required)

| sigil | name | holds |
|---|---|---|
| §G | goal | 1-3 lines. what + for whom. |
| §C | constraints | bullets. stack, upstream rules, non-goals. |
| §I | interfaces | external + cross-module surfaces. ids `I.<slug>`. |
| §V | invariants | numbered `V1`…. each testable. |
| §T | tasks | pipe table. ordered. |
| §B | bugs | pipe table. append-only. |

Heading form: `## §G goal`. Address form in prose: `§V.3`, `V3`, `I.session`, `§T.4`, `§B.2`.

## caveman encoding

Applies to all SPEC.md prose. Identifiers, paths, code, commands ! verbatim.

- drop articles, filler, hedges. fragments ok.
- 1 fact per line/bullet.
- symbols:

| sym | means |
|---|---|
| `!` | must |
| `⊥` | must not / forbidden |
| `?` | open question, needs user confirm |
| `→` | leads to / becomes / then |
| `∀` | for every |
| `≠` | differs from / isolated from |
| `∈` | belongs to |
| `~` | approx |

## §I item

`I.<slug>: <surface> — <shape>`. slug lowercase, `-` sep. one line + optional indented detail bullets.

## §V item

`V<n>: <rule>` — positive phrasing preferred (`! x` over `⊥ y`). ! testable: names observable behavior + where checked.
Optional trailing `[test: <test name or cmd>]`.

## §T table

Header exact: `id|status|task|cites`. one row per task. no leading/trailing pipes.

- id: `T<n>`, monotonic, never reused. order = execution order.
- status: `.` todo · `~` in progress · `x` done · `-` dropped (keep row).
- task: caveman, ≤ ~120 chars. one verifiable unit (ends in a passing check).
- cites: comma list of §V / §I deps, e.g. `V2,V5,I.session`. `-` if none.
- phase header rows allowed as markdown `### P<n> <name>` between table blocks; each block repeats header row.

## §B table

Header exact: `id|date|cause|fix`. append-only.

- id `B<n>` monotonic. date `YYYY-MM-DD`. cause = 1 caveman sentence root cause. fix = `V<n>` added, or `-` + short note.

## rules

- numbering monotonic across all of §V §T §B. ⊥ reuse, ⊥ renumber. dropped → keep id, mark.
- `build` writes only §T status cells. all other edits → `spec` skill.
- commit per task: `T<n>: <task>` + cited §V.
