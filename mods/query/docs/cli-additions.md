# query CLI reference

[↩ Back to query readme](../README.md)

Commands added by `query`, available over serial and authenticated remote CLI.

`<value>` denotes a required parameter.

## Command index

| Command | Purpose |
| --- | --- |
| [`q <item>;<item>…`](#q) | Run several read-only commands and return their replies in one |
| [`qr`](#qr) | Send the last `q` reply again |

## q

```text
q <item>;<item>…
```

Each item is a read command, optionally followed by filters: `<command>|<filter>|<filter>…`. At most 16 items.

| Filter | Keeps |
| --- | --- |
| `N` | Field N (1-based), split on commas when the reply has one, else on spaces |
| `key=` or `key:` | The value after the key, up to the next comma, space or line end; JSON `"key":` works too |
| `LN` | Line N |
| `~text` | The first line containing `text` |
| `#` | The first number, sign and decimals included |

**Response:** one value per item in request order, separated by the unit separator (0x1F). `?` marks an unknown command or setting, `!` a command that is not a read (or an unknown filter), and an empty value a filter that matched nothing. When the next value does not fit in one reply, the reply ends with 0x1E and the item number to resend from.

**Effect:** none; only `get <setting>` and these reads run: `ver`, `board`, `clock`, `region`, `powersaving`, `powersaving auto`, `powersaving safe`, `tryset`, `diag`, `sinkhole stats`, `sinkhole advert`, `sinkhole list [from]`, `sync.region`, `sync.region|radio|time|policy publish.status`, `stats-core`, `stats-radio`, `stats-packets`, `power`. Each runs with the caller's own permissions.

## qr

```text
qr
```

**Response:** the last `q` reply exactly as sent, or `?` when there is none since boot.

**Effect:** none; nothing runs again.

[↩ Back to query readme](../README.md)
