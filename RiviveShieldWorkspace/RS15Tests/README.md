# RS-15 isolated checks on Windows x64

The opt-in CMake targets exercise two different boundaries. Neither target is linked into the application.

| Target | What runs | What it can establish |
| --- | --- | --- |
| `rs15_owned_checks` | The existing RS-25 `WindowsOwnedDemoProcess` launches the fixed sibling `rs15_child.exe` twice. | The child's own PID and creation time match the retained handle. Session, generation, PID and creation-token mismatches are rejected. A short wait expires while the child is running. After fixture release the same handle reports exit code 37. |
| `rs15_dispatch_checks` | The stop-only `RepairExecutor` methods run with an in-memory repository and a process spy. | No mutation before a confirmed Prepared read, successful single-use claim, committed readback and live revalidation. Two concurrent claimants produce one simulated call. A lost acknowledgement, old receipt or uncertain effect cannot authorize a replay in these scenarios. |

The Windows test takes no executable or PID input. Its fixture signals readiness with a local event named using its own creation time and PID. The parent releases that event and waits for an actual exit observation. The child also has an eight-second fallback exit. All waits are test limits. The Windows test submits only expired or mismatched stop requests and never issues a valid forced stop.

## Provenance and scope

- The base is `feature/rs25-post-claim-revalidation` at `8f99f47af4d3b3361dc537fda974650f70546899`, ahead of `main` at `64de5872cf3b97319e60c0d2f0c08e20ac8f2990` at review time. It supplies the ownership adapter, preliminary policy and post-claim checks.
- The P3 tree including `contracts/p3_draft.hpp` matches `2f9267f23a058f3a6f6cdd29d240e6adf65129da`. The tests use those declarations directly.
- The executor was adapted from the local RS-18 rehearsal at `82a84bfff917f4cd5dab5fb2079d1dd8da520c53`, file `IncidentRuntime/Recovery.cpp`. Keep only one executor definition at integration. No change to the shared header, UML or SQLite schema is required by these tests.
- An authoritative committed read represents Prepared confirmation. The test store refuses that read on an unconfirmed save. The executor receives no save receipt in P3. The claim receipt comes only from the current CAS call. Historical revalidation is also checked separately with the same receipt and its current-cycle flag cleared.
- Reopening reconstructs test objects from a copied snapshot in memory. There is no SQLite durability or crash-recovery claim. The spy can return command success while the target is still running. Only a matching observed exit allows `Applied`. The executor does not mark an incident `Recovered`.

## Reproduce

Use an x64 Visual Studio C++ environment with CMake and Ninja. Use a private build directory and redirect temporary files and caches into the card directory. From `RiviveShieldWorkspace` in this isolated checkout, with `$card` set to the absolute RS-15 work directory, run the following PowerShell commands.

```powershell
$build = Join-Path $card 'x64-release'
cmake --preset x64-release -B $build -DCMAKE_TRY_COMPILE_CONFIGURATION=Release -DRIVIVE_BUILD_APP=OFF -DRIVIVE_BUILD_RS15_TESTS=ON "-DCMAKE_INSTALL_PREFIX=$card\install"
cmake --build $build --parallel 3 --target rs15_owned_checks rs15_dispatch_checks
ctest --test-dir $build -L '^RS15$' --no-tests=error -V --output-on-failure
ctest --test-dir $build -L '^RS15$' --no-tests=error --repeat until-fail:10 --output-on-failure
```

For the three process-free RS-25 regression suites, use the separate selection below. The other two historical RS-25 Windows tests launch a system command interpreter and are excluded from this scope.

```powershell
cmake --build $build --parallel 3 --target rs25_catalogue_checks rs25_proposal_checks rs25_post_claim_revalidation_checks
ctest --test-dir $build -R '^rs25_(catalogue|proposal|post_claim_revalidation)_checks$' --no-tests=error --output-on-failure
```

## Local results on 14 December 2026

Windows x64 Release, MSVC 19.51.36260, CMake 4.3.1-msvc1 and Ninja 1.13.2. Both P3 syntax checks passed with C++17, /W4, /WX and /permissive-. A clean build passed all five selected CTest targets. The isolated dispatch checks passed 40/40 and the real owned-child checks passed 31/31. The RS-25 catalogue, proposal and post-claim checks passed 16/16, 9/9 and 13/13. Both RS-15 targets also passed ten consecutive runs each. These counts are test assertions, not application acceptance.

## Integration gates

RS-13 must validate the exact current plan, evidence, identity and approval. RS-24 must prove durable Prepared and claim commits, atomic exclusion, recovery after uncertain commits and no replay after a real reopen. The coordinator retains responsibility for reconciliation, one active incident and one serialized action. A confirmed stop requires a separate read-only SQLite check with all writers stopped and a new plan and approval before any start. A failed or inconclusive check leaves the target stopped. Recovery also requires independent later functional evidence on the new process.

Review the existing adapter before enabling commands. Its graceful-stop path can mark a stop requested without sending a signal, and the pre-termination wait in its force-stop path does not distinguish a failed wait from a running process. This test scope does not exercise or approve either positive stop path.
