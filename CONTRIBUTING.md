# Contributing to EdgeC

## License and CLA

EdgeC is licensed under the Apache License 2.0 (see `LICENSE` and
`NOTICE`). The project names and certification marks are reserved
and are not licensed with the code. The commercial semantic layer
is not part of this repository.

All contributions are accepted under the Contributor License
Agreement in `CLA.md`. State your agreement in your pull request
(see CLA.md for the exact wording).

## Change discipline (single trunk)

There is forever one trunk. Product differences are expressed by
configuration, never by product-line branches. When a new product or
feature needs a change, work down this ladder and stop at the first
rung that fits:

1. **Configuration** — point tables, thresholds, tariffs, switches
   go into product configuration (with `schema_version` and
   migration / explicit-error rules; silent config breakage is a
   bug).
2. **Ports** — different behavior means a new port implementation:
   single-product-private code lives in the product's composition
   root, reusable SoC/peripheral/protocol implementations live in
   the infra layer. Domain/component code stays untouched.
3. **Additive** — missing capability means a new component or a new
   interface version. Public SDK/ABI contracts stay backward
   compatible (old versions are deprecated, not deleted); internal
   interfaces must not keep two faces forever — they carry a CI
   ratchet and a retirement ticket.
4. **Shared change (last resort)** — expand-contract, and the
   author is responsible for keeping every affected consumer's
   tests, budgets, and acceptance green. Toolchain, build-script,
   or guard-rule changes escalate CI to a full run.

Hard prohibitions:

- No `#ifdef <product-name>` in shared layers.
- No long-lived per-product branches. Shipped-firmware hotfixes use
  a release tag plus a short-lived branch, and the fix lands on the
  trunk first, then is cherry-picked to the tag.
- No new generic driver model / RTOS abstraction / HAL abstraction
  layers; porting happens in the composition root via
  consumer-defined ports.

## Pull requests

- One PR, one intent. Keep branches short-lived and delete them
  after merge.
- Include the CLA agreement line (see `CLA.md`).
- CI must be green, including architecture guards and budget gates.
