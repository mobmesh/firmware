# query

Batched, filtered reads of settings and status: one remote request returns many read-only values, so an app fills a page in one round trip instead of one per field.

- Reuses every existing `get` and read command, including other mods'; nothing is frozen per page in the firmware.
- The app sends the filters, so reply formats stay the app's concern.
- Read only: anything that is not on the read list is refused inside `q`.
- `qr` resends the last reply when it is lost in transit, without running anything again.

Commands: [CLI reference](docs/cli-additions.md).
