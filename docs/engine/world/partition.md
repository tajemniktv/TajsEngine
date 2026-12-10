# World partition

[World](README.md)

## Intended

One logical World should be able to host independently resident regions without
requiring each region to be an Editor Level. World owns region membership and
entity activation. Assets supplies data; Renderer chooses visible representations;
Graphics controls native GPU allocation and residency. Runtime drives the live
simulation lifecycle without becoming the authority on authored placement.

No cell file format or streaming scheduler is implied by today's Level or
Composition format. The behavior of independently resident cells remains planned
([#51](https://github.com/tajemniktv/TajsEngine/issues/51),
[#52](https://github.com/tajemniktv/TajsEngine/issues/52)).
