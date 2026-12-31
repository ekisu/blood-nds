# DNS on Nintendo DS

`nds.Dns` provides Blood 0.0.26's `std.sys.Dns`. Add it alongside `nds.Console`
when a game needs to turn a host name into IP addresses. Provide the layer in
`main` and request `std.sys.Dns` in helpers. The following example works
offline. To look up `"example.com"` instead, first join Wi-Fi with
`nds.Wifi.connect(20u32)`. Add `nds.Sockets` for subsequent socket calls.

```blood
namespace game

fn addresses(host: str) -> Vec<str> needs { std.sys.Dns } fails { std.sys.DnsError } {
    std.sys.Dns.resolve(host)?
}

pub fn main() -> u8 {
    provide { nds.Console, nds.Dns } {
        match try addresses("2001:0DB8::1") {
            .Ok(ips) => { for ip in ips { nds.Log.line(ip) } },
            .Err(e) => nds.Log.line("$e"),
        }
    }
    0u8
}
```

Resolve on the game thread, outside the frame loop. A name can block for
seconds **per family**. The association timeout above only covers joining
Wi-Fi. There is no DNS deadline or cancellation in this interface.

- A strict bare IPv4 or IPv6 literal is parsed locally, even offline. For
  example `2001:0DB8::1` returns `["2001:db8::1"]`. Give the port and any
  IPv6 interface index to `std.sys.SocketAddr` separately.
- Names use ASCII letters, digits, hyphens and underscores in labels of
  1–63 bytes. A final dot is allowed. The entire input must fit in 253 bytes.
  Use ASCII IDNA labels for international names. Invalid input, including
  ambiguous numeric addresses, fails with `InvalidHost` before any lookup.
- DSWifi's lwIP returns one address per `getaddrinfo` call. The layer asks
  for A first, then AAAA, restoring the console's saved DNS servers before
  each call. It frees each list before continuing. Results use canonical
  dotted-quad or RFC 5952 text in resolver order, keeping first occurrences.
  A DNS response with several records may yield only one per family.
- The two fixed output buffers hold four raw records per family (80 bytes
  total). An oversized list or `EAI_MEMORY` fails with `OutOfMemory`, even
  if one family succeeded. Otherwise a usable answer from either family
  suffices. A successful result always contains at least one address.

With no usable address, the first error is returned. Being offline gives
`TemporaryFailure`. An empty result or `EAI_NONAME` from both families gives
`NotFound`. lwIP reports many DNS failures as `EAI_FAIL` (`ServerFailure`),
so a timeout and a nonexistent name can look alike. Other `EAI_*` errors
become `Platform` with the DSWifi code. All errors carry the original host.
A DNS lookup leaves the network diagnostic shared by `nds.Http.problem()`,
`nds.Tls.problem()` and `nds.Transfer.problem()` unchanged.

## Tests without a network

Use the same `addresses` function in host tests with `std.sys.Dns.Memory`:

```blood
test "a game server has both addresses" {
    provide { std.sys.Dns.Memory } {
        std.sys.DnsTable.set("server.test", ["192.0.2.7", "2001:db8::7"])
        assert addresses("server.test")? == ["192.0.2.7", "2001:db8::7"]
    }
}
```

`provide { nds.Console.Emulated, nds.Dns }` in `blood-nds test` routes name
lookups to the emulated DS. It uses the console's Wi-Fi state, never the
host's resolver. `tests/dns` exercises the Blood layer and ARM9 adapter
together with a simulated `getaddrinfo`.
