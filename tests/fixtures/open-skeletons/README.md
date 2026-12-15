# Open trace inputs

Keep each unresolved scenario's original input here as a `.ctrace` file. Record the corresponding official trace under `open/` and `open-1.21.4/`, with its exact first mismatch in that directory's `EXPECTED.txt`. If the official harness rejects a scenario for a version, document that refusal in the version's `NOT_APPLICABLE.txt`. Include the scenario and applicable versions in `tools/gate/engine_inputs.txt`.

When both executors match all applicable versions, move the original input to `skeletons/` and the unchanged official traces to the corresponding harness directories. Record the Circuit reference under `reference/` and update the expectations, engine input list and compatibility evidence together.
