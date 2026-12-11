# World partition

[World](README.md)

## Intended

One live World can host independently resident regions. Streamed cells
contribute entities to the session's World, which owns region membership and
entity activation. Assets supplies data. Renderer chooses visible
representations, and Graphics controls native GPU allocation and residency.
Runtime drives the live simulation lifecycle.

No cell file format or streaming scheduler is implied by today's Level or
Composition format. The behavior of independently resident cells remains planned
([#51](https://github.com/tajemniktv/TajsEngine/issues/51),
[#52](https://github.com/tajemniktv/TajsEngine/issues/52)).
