# Archived: edge-cli legacy contract tooling

ADR-0010 retired the global contract compiler, YAML contract schema and global
TagID pool. The `edge-cli` subcommands that generated or linted those files
(`lint-contract`, and the old `create-product` / `create-driver` templates that
emitted `contracts/products/*.yaml`, `contracts/bindings/*` and
`edge_add_contract(...)`) were removed from the active CLI and archived here
for historical reference only.

Use current tooling instead:

- `python3 tools/scaffold.py target|domain|protocol|profile|device-map|eapp`
- `.local/linux-x86_64/bin/hx schema validate|gen|verify` for
  `targets/<product>/mappings/*.yaml`
- `docs/manuals/secondary_developer_guide.md` and
  `docs/design/IDENTIFIER_LAYERS.md`

`edge-cli migrate` remains active for SDK public-header migration only; it no
longer rewrites contract YAML.
