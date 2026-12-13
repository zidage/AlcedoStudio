# Code Style, Data Updates, and Terminology

These rules apply to all project-authored code, including tests and tooling. They are project-wide
requirements and do not depend on a task-specific skill being activated.
[AGENTS.md](../../AGENTS.md) gives the summary; this document is the full text.

Contents:

- [Language, formatting, and member names](#language-formatting-and-member-names)
- [Includes](#includes)
- [Update existing data through its owner](#update-existing-data-through-its-owner)
- [Necessary copies and snapshots](#necessary-copies-and-snapshots)
- [Require an executable interleaving before adding consistency mechanisms](#require-an-executable-interleaving-before-adding-consistency-mechanisms)
- [Naming and terminology](#naming-and-terminology)
- [Test and reference-data names](#test-and-reference-data-names)
- [Checks before completing relevant edits](#checks-before-completing-relevant-edits)

## Language, formatting, and member names

- Use C++20 and the repository's clang-format configuration (Google style, 100-column limit).
- Follow the repository's clang-tidy rules. Private members use a trailing `_`; public and
  protected members do not.
- Name types, functions, variables, and tests after the data they represent or the operation they
  perform. Apply the [terminology rules](#naming-and-terminology) to identifiers as well as prose.
- Use `std::thread` with an explicit join, and `std::atomic<bool>` for a stop request. Apple
  libc++ does not declare `std::jthread` or `std::stop_token` under `-std=c++20`;
  `scripts/check_std_jthread.py` fails CI on a use.
- Heap-allocate a `LibRaw` raw processor (`std::make_unique<LibRaw>()`). The object is large, and
  stack-allocated `LibRaw` objects have caused stack overflows in tests of this repository.
- A new source file starts with the copyright line and the licence identifier. See "Licence of
  contributions" in [CONTRIBUTING.md](../../CONTRIBUTING.md).

Formatting of existing files:

- Most existing files do not follow the clang-format style completely. Do not run `clang-format`
  on a whole existing file; it adds unrelated changes. Format new files completely. For existing
  files, format only the changed lines (`git clang-format`), and then review the diff for unrelated
  realignment.
- Use LF line endings only. See "Line endings" in [build_and_test.md](build_and_test.md).

## Includes

### Include the defining header; do not forward-declare by default

Do **not** add a `class` / `struct` / `enum` forward declaration to skip an include. Include the
header that defines the type.

A forward declaration is allowed only when every condition below is true:

- The type is used solely as a pointer or reference in that header (no members, `sizeof`,
  `std::optional`/`std::vector`/`std::unique_ptr` destruction, or inline method bodies that need
  a complete type).
- Including the defining header would create a real include cycle, or the header is a PIMPL / ABI
  boundary that must keep the type incomplete.
- The corresponding `.cpp` includes the defining header.

Compile-time savings, shorter includes, or "it only appears in a signature" is not enough. Qt and
other framework headers may already forward-declare their own types; do not copy that pattern into
Alcedo-owned headers.

### Include only the required OpenCV modules

Do **not** include the OpenCV umbrella header `<opencv2/opencv.hpp>` in project-authored code.
Include the header that defines each used API, such as `<opencv2/core/mat.hpp>`,
`<opencv2/imgproc.hpp>`, or `<opencv2/imgcodecs.hpp>`.

The umbrella header loads unrelated modules, including stitching headers whose `NO` enumerators
conflict with the Apple Objective-C `NO` macro in macOS Objective-C++ builds. When you remove an
umbrella include, add any required C++ standard-library headers and OpenCV module headers at their
direct use sites. Do not depend on transitive includes.

## Update existing data through its owner

**Do not create snapshots, mirror structs, or temporary copies of existing data structures just
to read, pass, or update their state.** Renaming a copy to `State`, `Context`, or `Payload` does not
make it acceptable. The rule concerns duplicated state, not the spelling of `snapshot`.

Use this order when implementing a read or update:

1. Identify the existing data structure and the service or component that owns it.
2. Read through the owner's API or a const reference/view with a valid lifetime and appropriate
   synchronization. Do not expose mutable internals or retain references beyond their safe lifetime.
3. Apply changes through a focused operation on that owner. Pass the fields or change description
   needed for the operation instead of copying the entire object, editing the copy, and writing it back.
4. Validate inputs before mutation and preserve the owner's invariants. Publish notifications only
   after the complete update is visible.

An **atomic operation** here means one logically indivisible update: observers cannot see partial
state, and concurrent changes cannot be silently overwritten. Use the existing transaction, lock,
or owning-thread mechanism as appropriate. This does not require `std::atomic` for every field and
does not authorize unsynchronized in-place writes. Keep failure behavior explicit; a failed update
must not leave partially applied state.

## Necessary copies and snapshots

A snapshot is allowed only when a concrete requirement needs independent state, such as a
consistent point-in-time package export. Before introducing one:

- Explain why an owner operation, scoped read, or minimal change description cannot satisfy the
  requirement. Convenience, avoiding an API change, or a generic claim of thread safety is insufficient.
- Document the purpose, captured fields, owner, lifetime, and consistency mechanism at the defining
  type or creation site. Copy only the data the requirement needs.
- Define whether the captured state is immutable or independently editable, and how it is released.
  Do not write an old copy back over live state without explicit conflict handling.
- Reuse an existing representation that meets the requirement rather than adding another parallel
  representation. An existing snapshot API is not permission to introduce more snapshots.

Ordinary scalar/value parameters and results are not prohibited. Review copies that duplicate an
existing object's state, especially whole objects, containers, and image buffers. Required algorithm
output buffers are not snapshots merely because they use separate storage.

## Require an executable interleaving before adding consistency mechanisms

Do not add a version, generation, epoch, token, cancellation protocol, stale-result guard, or
similar consistency mechanism for a race that is only theoretically possible. Before adding one,
identify all of the following in the current production call chain:

1. The exact two operations that can execute concurrently, including their owners, threads, or
   executors.
2. The exact two events that can be observed out of order, including the queue or callback boundary
   that permits the reordering.
3. An executable interleaving that reaches an incorrect state, together with a reproduction or test
   that drives that real path.

If no such interleaving exists, do not add the mechanism. Sequential state changes, possible future
parallelism, defensive programming, and tests that inject values production cannot produce are not
evidence of a race. This rule does not prohibit external-protocol identifiers, persisted format
versions, user-requested cancellation, or mechanisms backed by a documented executable
interleaving.

## Naming and terminology

### Scope and exceptions

The table below defines the scope of each restriction. Matching is case-insensitive and includes
compound identifiers and derived forms where applicable. Use names that state the actual operation,
artifact, comparison, or guarantee; replacing one vague label with another does not satisfy the rule.

Current LLMs often use `gate`, `contract`, `golden`, `smoke`, and `envelope` as jargon in code and
in text about code. These five terms are prohibited everywhere in the repository in their jargon
sense. Only their ordinary, literal sense is allowed, and only when the text really means that
sense. The table states the prohibited sense and the allowed literal sense of each term. Existing
matches are renamed when their file is touched.

Exact external API/framework/model identifiers are allowed where interoperability requires their
spelling. Keep that spelling at the integration site; do not propagate it into Alcedo-owned names or
surrounding prose. These rules may quote prohibited terms to define or explain the prohibition.

### Prohibited terms and concrete replacements

| Term | Scope | Required wording or behavior |
| --- | --- | --- |
| `hydration`, `hydrate`, and derived forms | Project-authored identifiers, tests, comments, documentation, plans, and user-facing text | Name the operation: read, load, populate, restore, or apply. |
| `gesture` and derived forms | Project-authored identifiers, tests, comments, documentation, plans, and user-facing text | Name the actual input: drag, pinch, input sequence, pointer release, or settled edit. |
| `golden` | Everything in the repository: identifiers, test and target names, filenames, comments, documentation, plans, commit and pull request text, and user-facing text | Prohibited in the sense "the trusted expected output" (golden file, golden test, golden image). State what is stored or verified: expected pixel values, serialized output, a reference image comparison with a stated tolerance, or a specific rendering result. The literal sense (the color gold, the Golden Gate Bridge) is allowed. |
| `smoke` | Everything in the repository: identifiers, test and target names, filenames, comments, documentation, plans, commit and pull request text, and user-facing text | Prohibited in the sense "a quick check that something runs" (smoke test, smoke run). State the behavior and expected result. A name that only means "something ran" is insufficient. The literal sense (smoke from a fire) is allowed. |
| `contract`, `contracts` | Everything in the repository: identifiers, tests, filenames, comments, documentation, plans, commit and pull request text, and user-facing text | Prohibited in the sense "an agreement between software parts". Name the exact item: function signature, interface, API specification, schema, protocol, invariant, precondition, postcondition, acceptance criterion, compatibility requirement, or performance target. The literal senses (a legal contract, the verb "to contract", contraction) are allowed. |
| `seed` used as a verb for a non-random operation | Project-authored code identifiers, tests, and comments | Use populate, insert, initialize, restore, copy, or apply. Conventional inputs to random-number generators, cryptographic primitives, and deterministic fuzz runs remain allowed. |
| `gate`, `gates`, `gated`, `gating`, and compound identifiers such as `InFlightGate` | Everything in the repository: identifiers, tests, comments, documentation, plans, commit and pull request text, and user-facing text | Prohibited in the sense "a checkpoint that admits or blocks something". Name the exact item: acceptance criteria, completion criteria, blocking item, requirement, precondition, standard, checklist, check, limit, lock, admission rule, or concurrency limit. The literal sense (a physical gate, an open gate, the Golden Gate Bridge) is allowed. Existing matches are renamed when their file is touched. |
| `envelope`, `envelop`, and derived forms | Everything in the repository: identifiers, tests, comments, documentation, plans, commit and pull request text, and user-facing text | Prohibited in the sense "a wrapper" or "a bounding range" (message envelope, performance envelope). Name the object or operation: `PipelineEditBatch::Make`/`Validate`/`CanonicalJSON`/`FromJSON`, `EncodePipelineRootState`/`DecodePipelineRootState`, `EncodePipelineDocumentCheckpoint`/`DecodePipelineDocumentCheckpoint`, queued `EditorSessionCommand`, worker `EditorSessionCompletion`, peak or sustained FP32/Tensor Core throughput, or the provider JSON fields actually parsed. The literal sense (a paper envelope for mail) is allowed. |

## Test and reference-data names

Every test must state the behavior, regression, invariant, or property it verifies. Unit,
integration, regression, property, and benchmark are useful categories, but each still needs an
explicit assertion goal.

Examples of concrete names:

- `NeuralEngineDemosaicsRealBayerRawPatchToValidRgb`
- `LoadFailureReportsErrorAndKeepsCacheCold`
- `RenderedPixelsMatchReferenceWithinTolerance`
- `SerializedEditHistoryMatchesExpectedJson`

For stored expected results, name the actual contents and purpose, such as
`expected_edit_history.json` or `exposure_plus_one_expected_pixels.exr`. A file comparison alone
does not explain the behavior being checked: the test must identify the output, comparison rule,
and tolerance where relevant. Do not mechanically replace `golden` with `baseline` or `reference`
without making those details clear.

## Checks before completing relevant edits

- Search first-party source, tests, docs, and plans for prohibited project-wide terminology. Review
  matches against the scope and external-identifier exception above.
- Replace prohibited names in touched code and update their callers, test registrations, and links
  together. When touching a non-conventional `seed` verb, rename it in the same change.
- For roadmap edits, search the entire `docs/roadmap/` tree, including filenames. Rename violating
  linked files and update their references.
- Review added copies and snapshot types against the data-update rules above; verify that each
  exception has a concrete need and a defined consistency mechanism.
- Review new `class` / `struct` / `enum` forward declarations in touched first-party headers.
  Replace them with the defining include unless the cycle / PIMPL exception above applies.
