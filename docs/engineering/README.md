# Engineering

[Architecture](../architecture.md)

The build assembles the engine and hosts, and enforces source boundaries.
Engine-aware commands run through the application or its shared services;
external tools orchestrate builds, captures, benchmark runs and validation.
Native subsystem tests live with their corresponding test owners; fixtures
and host workflows are separate from production state. Lab is an ordinary
project, not a required engine layer.

Instrumentation belongs to the system that owns the measured work. Collection,
aggregation and third-party integrations can live outside the engine;
separate tools are justified by process isolation, not by a second set of
runtime rules.

[Development guides](../guides/README.md) · [Validation and evidence](../validation/README.md)
