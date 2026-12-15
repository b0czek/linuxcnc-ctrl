#!/usr/bin/env bash

set -euo pipefail

readonly SOURCE_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
readonly TEMP_DIR="$(mktemp -d)"
trap 'rm -rf -- "${TEMP_DIR}"' EXIT

fail() {
  echo "patch-stack test failed: $*" >&2
  exit 1
}

assert_clean() {
  [[ -z "$(git -C "$1" status --porcelain --untracked-files=all)" ]] || \
    fail "$1 is not clean"
}

readonly UPSTREAM="${TEMP_DIR}/upstream"
readonly STACK="${TEMP_DIR}/stack"
readonly TARGET="${TEMP_DIR}/target"
readonly STALE="${TEMP_DIR}/stale"
readonly ADOPT="${TEMP_DIR}/adopt"
readonly REPLAY="${TEMP_DIR}/replay"
readonly PARTIAL="${TEMP_DIR}/partial"
readonly WRONG_BASE="${TEMP_DIR}/wrong-base"
readonly MERGED="${TEMP_DIR}/merged"

mkdir -p "${UPSTREAM}" "${STACK}"
cp "${SOURCE_DIR}/apply.sh" "${SOURCE_DIR}/refresh.sh" "${SOURCE_DIR}/series.sh" \
  "${STACK}/"
git -C "${UPSTREAM}" init --quiet
git -C "${UPSTREAM}" config user.name "Patch Stack Test"
git -C "${UPSTREAM}" config user.email "patch-stack-test@example.invalid"

printf 'base\n' >"${UPSTREAM}/base.txt"
git -C "${UPSTREAM}" add base.txt
git -C "${UPSTREAM}" commit --quiet -m "upstream base"
base_revision="$(git -C "${UPSTREAM}" rev-parse HEAD)"
printf '%s\n' "${base_revision}" >"${STACK}/base-revision"

printf 'first\n' >"${UPSTREAM}/first.txt"
git -C "${UPSTREAM}" add first.txt
git -C "${UPSTREAM}" commit --quiet -m "fixture: first patch"
git -C "${UPSTREAM}" format-patch --zero-commit --no-signature --stdout -1 \
  >"${STACK}/0001-first.patch"

printf 'second\n' >"${UPSTREAM}/second.txt"
git -C "${UPSTREAM}" add second.txt
git -C "${UPSTREAM}" commit --quiet -m "fixture: second patch"
git -C "${UPSTREAM}" format-patch --zero-commit --no-signature --stdout -1 \
  >"${STACK}/0002-second.patch"
printf '%s\n' 0001-first.patch 0002-second.patch >"${STACK}/series"

git clone --quiet "${UPSTREAM}" "${TARGET}"
git -C "${TARGET}" checkout --quiet --detach "${base_revision}"
"${STACK}/apply.sh" "${TARGET}" >/dev/null
[[ "$(git -C "${TARGET}" branch --show-current)" == \
  "linuxcnc-ctrl/patch-stack" ]] || fail "managed branch was not selected"
[[ "$(git -C "${TARGET}" rev-list --count "${base_revision}..HEAD")" == 2 ]] || \
  fail "materialization did not create one commit per patch"
[[ "$(git -C "${TARGET}" log -2 --format=%s)" == $'fixture: second patch\nfixture: first patch' ]] || \
  fail "patch commit subjects or order are incorrect"
assert_clean "${TARGET}"

first_tip="$(git -C "${TARGET}" rev-parse HEAD)"
"${STACK}/apply.sh" "${TARGET}" >/dev/null
[[ "$(git -C "${TARGET}" rev-parse HEAD)" == "${first_tip}" ]] || \
  fail "idempotent materialization changed the tip"

printf 'unrelated\n' >"${TARGET}/unrelated.txt"
if "${STACK}/apply.sh" "${TARGET}" >/dev/null 2>&1; then
  fail "dirty checkout was accepted"
fi
rm "${TARGET}/unrelated.txt"

git clone --quiet "${TARGET}" "${PARTIAL}"
git -C "${PARTIAL}" switch --quiet linuxcnc-ctrl/patch-stack
git -C "${PARTIAL}" reset --quiet --hard HEAD^
if "${STACK}/apply.sh" "${PARTIAL}" >/dev/null 2>&1; then
  fail "partial managed stack was accepted"
fi

git clone --quiet "${UPSTREAM}" "${WRONG_BASE}"
if "${STACK}/apply.sh" "${WRONG_BASE}" >/dev/null 2>&1; then
  fail "checkout at the wrong base was accepted"
fi

git clone --quiet "${UPSTREAM}" "${STALE}"
git -C "${STALE}" checkout --quiet --detach "${base_revision}"
"${STACK}/apply.sh" "${STALE}" >/dev/null

git -C "${TARGET}" config user.name "Patch Stack Test"
git -C "${TARGET}" config user.email "patch-stack-test@example.invalid"
printf 'third\n' >"${TARGET}/third.txt"
git -C "${TARGET}" add third.txt
git -C "${TARGET}" commit --quiet -m "fixture: third patch"
"${STACK}/refresh.sh" "${TARGET}" >/dev/null
[[ "$(find "${STACK}" -maxdepth 1 -name '*.patch' | wc -l)" == 3 ]] || \
  fail "refresh did not add the new patch"
[[ "$(<"${STACK}/series")" == $'0001-first.patch\n0002-second.patch\n0003-fixture-third-patch.patch' ]] || \
  fail "refresh did not append the new patch to the series"
normalized_tip="$(git -C "${TARGET}" rev-parse HEAD)"
"${STACK}/apply.sh" "${TARGET}" >/dev/null
[[ "$(git -C "${TARGET}" rev-parse HEAD)" == "${normalized_tip}" ]] || \
  fail "refreshed branch was not normalized to the replayable commit IDs"

if "${STACK}/apply.sh" "${STALE}" >/dev/null 2>&1; then
  fail "stale managed stack was accepted without --rebuild"
fi
"${STACK}/apply.sh" --rebuild "${STALE}" >/dev/null
[[ "$(git -C "${STALE}" rev-list --count "${base_revision}..HEAD")" == 3 ]] || \
  fail "rebuild did not install the refreshed stack"
[[ "$(git -C "${STALE}" for-each-ref --format='%(refname)' \
  'refs/heads/linuxcnc-ctrl/backups/patch-stack-*' | wc -l)" -ge 1 ]] || \
  fail "rebuild did not retain a backup branch"
assert_clean "${STALE}"

git clone --quiet "${UPSTREAM}" "${ADOPT}"
git -C "${ADOPT}" checkout --quiet --detach "${base_revision}"
while IFS= read -r patch; do
  git -C "${ADOPT}" apply "${STACK}/${patch}"
done <"${STACK}/series"
"${STACK}/apply.sh" --adopt "${ADOPT}" >/dev/null
[[ "$(git -C "${ADOPT}" branch --show-current)" == \
  "linuxcnc-ctrl/patch-stack" ]] || fail "adoption did not create the managed branch"
assert_clean "${ADOPT}"

git -C "${ADOPT}" switch --quiet --detach "${base_revision}"
while IFS= read -r patch; do
  git -C "${ADOPT}" apply "${STACK}/${patch}"
done <"${STACK}/series"
printf 'unrelated\n' >"${ADOPT}/unrelated.txt"
if "${STACK}/apply.sh" --adopt --branch linuxcnc-ctrl/adopt-reject \
  "${ADOPT}" >/dev/null 2>&1; then
  fail "adoption accepted an unrelated change"
fi

git clone --quiet "${UPSTREAM}" "${REPLAY}"
git -C "${REPLAY}" checkout --quiet --detach "${base_revision}"
"${STACK}/apply.sh" --detach "${REPLAY}" >/dev/null
[[ -z "$(git -C "${REPLAY}" branch --show-current)" ]] || \
  fail "--detach created a branch"
[[ "$(git -C "${REPLAY}" rev-parse HEAD^{tree})" == \
  "$(git -C "${TARGET}" rev-parse HEAD^{tree})" ]] || \
  fail "refreshed patches did not round-trip to the same tree"
[[ "$(git -C "${REPLAY}" rev-parse HEAD)" == \
  "$(git -C "${TARGET}" rev-parse HEAD)" ]] || \
  fail "refreshed patches did not reproduce deterministic commit IDs"
assert_clean "${REPLAY}"

git clone --quiet "${TARGET}" "${MERGED}"
git -C "${MERGED}" switch --quiet linuxcnc-ctrl/patch-stack
git -C "${MERGED}" config user.name "Patch Stack Test"
git -C "${MERGED}" config user.email "patch-stack-test@example.invalid"
git -C "${MERGED}" switch --quiet -c fixture-side HEAD^
printf 'side\n' >"${MERGED}/side.txt"
git -C "${MERGED}" add side.txt
git -C "${MERGED}" commit --quiet -m "fixture: side"
git -C "${MERGED}" switch --quiet linuxcnc-ctrl/patch-stack
printf 'main\n' >"${MERGED}/main.txt"
git -C "${MERGED}" add main.txt
git -C "${MERGED}" commit --quiet -m "fixture: main"
git -C "${MERGED}" merge --quiet --no-ff fixture-side -m "fixture: merge"
if "${STACK}/refresh.sh" "${MERGED}" >/dev/null 2>&1; then
  fail "refresh accepted a merge commit"
fi

readonly GAP_STACK="${TEMP_DIR}/gap-stack"
readonly GAP="${TEMP_DIR}/gap"
readonly GAP_DUPLICATE="${TEMP_DIR}/gap-duplicate"
mkdir -p "${GAP_STACK}"
cp "${SOURCE_DIR}/apply.sh" "${SOURCE_DIR}/refresh.sh" "${SOURCE_DIR}/series.sh" \
  "${STACK}/base-revision" "${GAP_STACK}/"
cp "${STACK}/0001-first.patch" "${GAP_STACK}/0001-first.patch"
cp "${STACK}/0002-second.patch" "${GAP_STACK}/0004-second.patch"
printf '%s\n' 0001-first.patch 0004-second.patch >"${GAP_STACK}/series"

git clone --quiet "${UPSTREAM}" "${GAP}"
git -C "${GAP}" checkout --quiet --detach "${base_revision}"
"${GAP_STACK}/apply.sh" "${GAP}" >/dev/null || \
  fail "a gap left by a removed patch was rejected"
[[ "$(git -C "${GAP}" rev-list --count "${base_revision}..HEAD")" == 2 ]] || \
  fail "gapped series did not create one commit per patch"

git -C "${GAP}" config user.name "Patch Stack Test"
git -C "${GAP}" config user.email "patch-stack-test@example.invalid"
printf 'appended\n' >"${GAP}/appended.txt"
git -C "${GAP}" add appended.txt
git -C "${GAP}" commit --quiet -m "fixture: appended patch"
"${GAP_STACK}/refresh.sh" "${GAP}" >/dev/null
[[ -f "${GAP_STACK}/0001-first.patch" && \
  -f "${GAP_STACK}/0004-second.patch" ]] || \
  fail "refresh renumbered a gapped series"
[[ -f "${GAP_STACK}/0005-fixture-appended-patch.patch" ]] || \
  fail "refresh did not number the appended patch after the highest number"
[[ "$(find "${GAP_STACK}" -maxdepth 1 -name '*.patch' | wc -l)" == 3 ]] || \
  fail "refresh of a gapped series produced unexpected patch files"

readonly INSERTED="${TEMP_DIR}/inserted"
mapfile -t gap_commits < <(git -C "${GAP}" rev-list --reverse "${base_revision}..HEAD")
git -C "${GAP}" reset --quiet --hard "${gap_commits[0]}"
printf 'inserted\n' >"${GAP}/inserted.txt"
git -C "${GAP}" add inserted.txt
git -C "${GAP}" commit --quiet -m "fixture: inserted patch"
git -C "${GAP}" cherry-pick "${gap_commits[@]:1}" >/dev/null
cp "${GAP_STACK}/0004-second.patch" "${TEMP_DIR}/0004-before-insert.patch"
"${GAP_STACK}/refresh.sh" "${GAP}" >/dev/null
[[ "$(<"${GAP_STACK}/series")" == $'0001-first.patch\n0006-fixture-inserted-patch.patch\n0004-second.patch\n0005-fixture-appended-patch.patch' ]] || \
  fail "refresh did not give an inserted patch the next number at its position"
cmp -s "${TEMP_DIR}/0004-before-insert.patch" "${GAP_STACK}/0004-second.patch" || \
  fail "an insertion changed a later patch file"
git clone --quiet "${UPSTREAM}" "${INSERTED}"
git -C "${INSERTED}" checkout --quiet --detach "${base_revision}"
"${GAP_STACK}/apply.sh" --detach "${INSERTED}" >/dev/null
[[ "$(git -C "${INSERTED}" log -4 --reverse --format=%s)" == $'fixture: first patch\nfixture: inserted patch\nfixture: second patch\nfixture: appended patch' ]] || \
  fail "apply did not follow the series order"

git -C "${GAP}" commit --quiet --amend -m "fixture: appended patch, reworded"
"${GAP_STACK}/refresh.sh" "${GAP}" >/dev/null
[[ "$(tail -n 1 "${GAP_STACK}/series")" == 0005-fixture-appended-patch.patch ]] || \
  fail "a reworded patch did not keep its filename"
[[ "$(find "${GAP_STACK}" -maxdepth 1 -name '*.patch' | wc -l)" == 4 ]] || \
  fail "a reworded patch produced unexpected patch files"

git -C "${GAP}" commit --quiet --amend -m "[fixture] appended patch"
"${GAP_STACK}/refresh.sh" "${GAP}" >/dev/null
printf 'later\n' >"${GAP}/later.txt"
git -C "${GAP}" add later.txt
git -C "${GAP}" commit --quiet -m "fixture: later patch"
"${GAP_STACK}/refresh.sh" "${GAP}" >/dev/null || \
  fail "a subject starting with brackets did not match its patch file"
[[ "$(tail -n 2 "${GAP_STACK}/series")" == $'0005-fixture-appended-patch.patch\n0007-fixture-later-patch.patch' ]] || \
  fail "a subject starting with brackets lost its filename"

printf 'upstream fix\n' >"${GAP}/upstream-fix.txt"
git -C "${GAP}" add upstream-fix.txt
git -C "${GAP}" commit --quiet -m "fixture: upstream fix"
git -C "${GAP}" format-patch --zero-commit --no-signature --stdout -1 \
  >"${GAP_STACK}/upstream-fix.patch"
printf 'upstream-fix.patch\n' >>"${GAP_STACK}/series"
printf 'own\n' >"${GAP}/own.txt"
git -C "${GAP}" add own.txt
git -C "${GAP}" commit --quiet -m "fixture: own patch"
"${GAP_STACK}/refresh.sh" "${GAP}" >/dev/null
[[ "$(tail -n 2 "${GAP_STACK}/series")" == $'upstream-fix.patch\n0008-fixture-own-patch.patch' ]] || \
  fail "an upstream backport lost its name or took a patch number"

cp -R "${GAP_STACK}" "${TEMP_DIR}/gap-stack-before"
gap_tip="$(git -C "${GAP}" rev-parse HEAD)"
printf 'again\n' >"${GAP}/again.txt"
git -C "${GAP}" add again.txt
git -C "${GAP}" commit --quiet -m "fixture: later patch"
if "${GAP_STACK}/refresh.sh" "${GAP}" >/dev/null 2>&1; then
  fail "refresh accepted two commits with the same subject"
fi
diff -r "${TEMP_DIR}/gap-stack-before" "${GAP_STACK}" >/dev/null || \
  fail "a refused refresh changed patch files"

git -C "${GAP}" reset --quiet --hard "${gap_tip}~1"
printf 'replacement\n' >"${GAP}/replacement.txt"
git -C "${GAP}" add replacement.txt
git -C "${GAP}" commit --quiet -m "fixture: replacement patch"
if "${GAP_STACK}/refresh.sh" "${GAP}" >/dev/null 2>&1; then
  fail "a dropped patch handed its file to a different new patch"
fi
diff -r "${TEMP_DIR}/gap-stack-before" "${GAP_STACK}" >/dev/null || \
  fail "a refused refresh changed patch files"
git -C "${GAP}" reset --quiet --hard "${gap_tip}"

readonly UNLISTED="${TEMP_DIR}/unlisted"
cp "${GAP_STACK}/0001-first.patch" "${GAP_STACK}/0007-unlisted.patch"
git clone --quiet "${UPSTREAM}" "${UNLISTED}"
git -C "${UNLISTED}" checkout --quiet --detach "${base_revision}"
if "${GAP_STACK}/apply.sh" --detach "${UNLISTED}" >/dev/null 2>&1; then
  fail "a patch file missing from the series was accepted"
fi
rm "${GAP_STACK}/0007-unlisted.patch"

cp "${GAP_STACK}/0001-first.patch" "${GAP_STACK}/0004-duplicate.patch"
printf '0004-duplicate.patch\n' >>"${GAP_STACK}/series"
git clone --quiet "${UPSTREAM}" "${GAP_DUPLICATE}"
git -C "${GAP_DUPLICATE}" checkout --quiet --detach "${base_revision}"
if "${GAP_STACK}/apply.sh" --detach "${GAP_DUPLICATE}" >/dev/null 2>&1; then
  fail "a duplicated patch number was accepted"
fi

readonly SOURCES_ROOT="${TEMP_DIR}/sources-root"
readonly SOURCES_STACK="${SOURCES_ROOT}/linuxcnc-patches"
readonly SOURCES="${TEMP_DIR}/sources"
readonly SOURCES_COPY="${TEMP_DIR}/sources-copy"
readonly SOURCES_SUBJECT="linuxcnc-ctrl: add sources kept outside the patch series"
mkdir -p "${SOURCES_STACK}" "${SOURCES_ROOT}/native/lib/include"
cp "${SOURCE_DIR}/apply.sh" "${SOURCE_DIR}/refresh.sh" "${SOURCE_DIR}/series.sh" \
  "${STACK}/base-revision" "${STACK}/0001-first.patch" "${STACK}/0002-second.patch" \
  "${SOURCES_STACK}/"
printf '%s\n' 0001-first.patch 0002-second.patch >"${SOURCES_STACK}/series"
printf 'int lib;\n' >"${SOURCES_ROOT}/native/lib/lib.cc"
printf '#pragma once\n' >"${SOURCES_ROOT}/native/lib/include/lib.hh"
printf '%s\n' '# fixture sources' '' \
  'native/lib/lib.cc src/lib/lib.cc' \
  'native/lib/include/lib.hh src/lib/lib.hh' >"${SOURCES_STACK}/sources"

git clone --quiet "${UPSTREAM}" "${SOURCES}"
git -C "${SOURCES}" checkout --quiet --detach "${base_revision}"
"${SOURCES_STACK}/apply.sh" "${SOURCES}" >/dev/null || fail "apply with sources failed"
[[ "$(git -C "${SOURCES}" log -3 --reverse --format=%s)" == \
  $'fixture: first patch\nfixture: second patch\n'"${SOURCES_SUBJECT}" ]] || \
  fail "the sources commit does not follow the patches"
cmp -s "${SOURCES_ROOT}/native/lib/lib.cc" "${SOURCES}/src/lib/lib.cc" && \
  cmp -s "${SOURCES_ROOT}/native/lib/include/lib.hh" "${SOURCES}/src/lib/lib.hh" || \
  fail "sources were not copied to their LinuxCNC paths"
assert_clean "${SOURCES}"
sources_tip="$(git -C "${SOURCES}" rev-parse HEAD)"
"${SOURCES_STACK}/apply.sh" "${SOURCES}" >/dev/null
[[ "$(git -C "${SOURCES}" rev-parse HEAD)" == "${sources_tip}" ]] || \
  fail "idempotent materialization with sources changed the tip"

git clone --quiet "${UPSTREAM}" "${SOURCES_COPY}"
git -C "${SOURCES_COPY}" checkout --quiet --detach "${base_revision}"
"${SOURCES_STACK}/apply.sh" --detach "${SOURCES_COPY}" >/dev/null
[[ "$(git -C "${SOURCES_COPY}" rev-parse HEAD)" == "${sources_tip}" ]] || \
  fail "the sources commit is not deterministic"

git -C "${SOURCES}" config user.name "Patch Stack Test"
git -C "${SOURCES}" config user.email "patch-stack-test@example.invalid"
printf 'third\n' >"${SOURCES}/third.txt"
git -C "${SOURCES}" add third.txt
git -C "${SOURCES}" commit --quiet -m "fixture: third patch"
"${SOURCES_STACK}/refresh.sh" "${SOURCES}" >/dev/null || \
  fail "refresh with a sources commit failed"
[[ "$(<"${SOURCES_STACK}/series")" == $'0001-first.patch\n0002-second.patch\n0003-fixture-third-patch.patch' ]] || \
  fail "refresh exported the sources commit as a patch"
! grep -q 'src/lib' "${SOURCES_STACK}"/*.patch || \
  fail "a patch carries the sources"
[[ "$(git -C "${SOURCES}" log -1 --format=%s)" == "${SOURCES_SUBJECT}" ]] || \
  fail "refresh did not move the sources commit after the patches"
assert_clean "${SOURCES}"
sources_tip="$(git -C "${SOURCES}" rev-parse HEAD)"
"${SOURCES_STACK}/apply.sh" "${SOURCES}" >/dev/null
[[ "$(git -C "${SOURCES}" rev-parse HEAD)" == "${sources_tip}" ]] || \
  fail "refresh did not normalize the branch to the replayed commits and sources"

printf 'int lib = 1;\n' >"${SOURCES}/src/lib/lib.cc"
git -C "${SOURCES}" commit --quiet -am "fixture: edit a copy"
cp -R "${SOURCES_STACK}" "${TEMP_DIR}/sources-stack-before"
if "${SOURCES_STACK}/refresh.sh" "${SOURCES}" >/dev/null 2>&1; then
  fail "refresh accepted a patch that changes a listed source"
fi
diff -r "${TEMP_DIR}/sources-stack-before" "${SOURCES_STACK}" >/dev/null || \
  fail "a refused refresh changed patch files"
git -C "${SOURCES}" reset --quiet --hard "${sources_tip}"

printf 'int lib = 2;\n' >"${SOURCES_ROOT}/native/lib/lib.cc"
if "${SOURCES_STACK}/apply.sh" "${SOURCES}" >/dev/null 2>&1; then
  fail "a stack with changed sources was accepted without --rebuild"
fi
if "${SOURCES_STACK}/refresh.sh" "${SOURCES}" >/dev/null 2>&1; then
  fail "refresh accepted copies that differ from the sources"
fi
"${SOURCES_STACK}/apply.sh" --rebuild "${SOURCES}" >/dev/null
cmp -s "${SOURCES_ROOT}/native/lib/lib.cc" "${SOURCES}/src/lib/lib.cc" || \
  fail "rebuild did not take the changed sources"
assert_clean "${SOURCES}"

printf 'int lib = 3;\n' >"${SOURCES_ROOT}/native/lib/lib.cc"
git -C "${SOURCES}" reset --quiet --hard HEAD^
"${SOURCES_STACK}/refresh.sh" "${SOURCES}" >/dev/null || \
  fail "refresh without a sources commit failed"
[[ "$(git -C "${SOURCES}" log -1 --format=%s)" == "${SOURCES_SUBJECT}" ]] && \
  cmp -s "${SOURCES_ROOT}/native/lib/lib.cc" "${SOURCES}/src/lib/lib.cc" || \
  fail "refresh did not add the current sources"
assert_clean "${SOURCES}"

git clone --quiet "${UPSTREAM}" "${TEMP_DIR}/clash"
git -C "${TEMP_DIR}/clash" checkout --quiet --detach "${base_revision}"
printf '%s\n' 'native/lib/lib.cc first.txt' >"${SOURCES_STACK}/sources"
if "${SOURCES_STACK}/apply.sh" --detach "${TEMP_DIR}/clash" >/dev/null 2>&1; then
  fail "a source that replaces a file of the patches was accepted"
fi

echo "patch-stack tests passed"
