# Releasing

Tags are releases. netchan carries one version in `src/netchan.h`, the
`NETCHAN_VERSION_STRING` string and the `NETCHAN_VERSION_*` macros beside it,
and a tag `vX.Y.Z` is cut only when that version is meant to ship.

Between tags the base version holds steady while `git describe` supplies the
increment. A build off an untagged commit reports something like
`0.12.0-59-gabc1234`, meaning 59 commits past `v0.12.0`. So the reported version
keeps moving even though the tag does not, and the base number in the header is
bumped at release time rather than on every commit.

## What a version means

SemVer, `vMAJOR.MINOR.PATCH`. Wire compatibility holds within a minor version
and no further, because there is no version negotiation on the wire: a skew
between two peers shows up as a handshake that never completes. A wire change
bumps at least the minor. `CHANGELOG.md` records which release carried one.

## Cutting a release

1. Write the release's section in `CHANGELOG.md`, headed `## X.Y.Z -
   YYYY-MM-DD`. The release workflow reads the notes from the section whose
   heading matches the tag, so the version in the heading has to match exactly.
2. Bump `NETCHAN_VERSION_STRING` and the `NETCHAN_VERSION_*` macros in
   `src/netchan.h` to the same number.
3. Commit the bump and the changelog together.
4. Tag that commit: `git tag vX.Y.Z`.
5. Push the tag when you are ready to publish: `git push origin vX.Y.Z`.

The push is deliberate and manual. `release.yml` fires on a `vX.Y.Z` tag. It
refuses to publish if the tag does not equal `NETCHAN_VERSION_STRING`, builds
and runs the tests, then attaches a source tarball and its `.sha256`.
`tools/vendor.sh` is what fetches and verifies that tarball; see
`VENDORING.md`. `pages.yml` publishes the documentation site on the same tag.

## Between releases

The base version in `src/netchan.h` is not bumped per commit. Leave it at the
last release until you cut the next one, and let `git describe` carry the count
in the meantime. The one hard rule is step 2: the tag and the header have to
agree, or the release workflow stops before it publishes.
