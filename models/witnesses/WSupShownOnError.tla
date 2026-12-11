-------------------------- MODULE WSupShownOnError --------------------------
\* Reversed witness: a new model is said for a turn that erred before any progress (the harness refused the model,
\* then wrote text), so a switch that failed shows. Its cfg replaces ShownOnError with TRUE. ShownInEffect must reject
\* it.
EXTENDS MCSupervisor
=============================================================================
