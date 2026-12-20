# HERMES: working conventions

- Languages: Markdown for docs and planning, **C for the golden model**, **Verilog for RTL**, Python for the assembler and tooling. Target: IHP SG13G2 (CMOS5L) through the Tiny Tapeout 8x4-tile template.
- `docs/hermes_isa.md` is the spec. `model/hermes_model.c` must match it exactly. Change both together, and bump the spec version when the ISA changes.
- `src/` (the RTL) must match the model cycle for cycle: `make test-rtl` re-runs every model testbench in lockstep (`test/rtl/lockstep.cpp`) and fuzzes. Any model change needs the matching RTL change in the same commit. New engine state must be added to the lockstep comparison.
- **Review `WIP.md` at every milestone** (end of each schedule week in `docs/plan/03_project_plan.md`), before any ISA freeze, and before the final write-up. Put deferred, non-core items there instead of leaving TODOs in code.
- `make test` must pass before every commit. New protocol programs go in `programs/` with a model test that checks the pins using an independent reference decoder.
- Deadline: 2027-01-18 23:59 AoE. RTL freeze: Jan 13.
