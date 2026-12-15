#!/usr/bin/env bash

set -euo pipefail

readonly PATCH_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
readonly BASE_REVISION_FILE="${PATCH_DIR}/base-revision"
readonly COMMITTER_NAME="linuxcnc-ctrl patch stack"
readonly COMMITTER_EMAIL="patch-stack@linuxcnc-ctrl.local"

fail() {
  echo "$*" >&2
  exit 1
}

if [[ $# -ne 1 ]]; then
  echo "Usage: $0 /path/to/linuxcnc" >&2
  exit 2
fi

[[ -f "${BASE_REVISION_FILE}" ]] || \
  fail "Missing LinuxCNC base revision file: ${BASE_REVISION_FILE}"
readonly BASE_REVISION="$(<"${BASE_REVISION_FILE}")"
readonly LINUXCNC_DIR="$1"

git -C "${LINUXCNC_DIR}" rev-parse --is-inside-work-tree >/dev/null 2>&1 || \
  fail "Not a Git checkout: ${LINUXCNC_DIR}"
[[ -z "$(git -C "${LINUXCNC_DIR}" status --porcelain --untracked-files=all)" ]] || \
  fail "LinuxCNC checkout must be completely clean before refreshing patches"
git -C "${LINUXCNC_DIR}" merge-base --is-ancestor "${BASE_REVISION}" HEAD || \
  fail "Patch branch is not based on the pinned LinuxCNC revision"
current_branch="$(git -C "${LINUXCNC_DIR}" symbolic-ref --quiet --short HEAD || true)"
[[ -n "${current_branch}" ]] || \
  fail "Refresh requires a checked-out patch branch, not detached HEAD"
[[ -z "$(git -C "${LINUXCNC_DIR}" rev-list --merges "${BASE_REVISION}..HEAD")" ]] || \
  fail "Patch stack must be linear; merge commits are not supported"

mapfile -t commits < <(git -C "${LINUXCNC_DIR}" rev-list --reverse \
  "${BASE_REVISION}..HEAD")
[[ ${#commits[@]} -gt 0 ]] || fail "No patch commits found after the pinned base"

source "${PATCH_DIR}/series.sh"
read_series "${PATCH_DIR}"
existing_patches=("${series_files[@]}")
[[ ${#commits[@]} -ge ${#existing_patches[@]} ]] || \
  fail "Refusing to remove patches implicitly; delete obsolete patch files and their series entries explicitly first"

# Map commits to existing patches by subject, so an inserted, moved or
# appended commit never takes another patch's filename. A patch whose subject
# changed is paired with the one unmatched commit, if there is exactly one of
# each.
declare -A file_by_subject=()
highest_number=0
for filename in "${existing_patches[@]}"; do
  # -b strips only "[PATCH]", so a subject that starts with its own brackets
  # matches the commit's subject.
  subject="$(git mailinfo -b /dev/null /dev/null <"${PATCH_DIR}/${filename}" | \
    sed -n 's/^Subject: //p')"
  [[ -n "${subject}" ]] || fail "Patch ${filename} has no subject"
  [[ -z "${file_by_subject[${subject}]:-}" ]] || \
    fail "Patches ${file_by_subject[${subject}]} and ${filename} share a subject"
  file_by_subject[${subject}]="${filename}"
  [[ "${filename}" =~ ^[0-9]{4}- ]] || continue
  number=$((10#${filename:0:4}))
  ((number <= highest_number)) || highest_number=${number}
done

declare -A commit_by_subject=()
for commit in "${commits[@]}"; do
  subject="$(git -C "${LINUXCNC_DIR}" show -s --format=%s "${commit}")"
  [[ -z "${commit_by_subject[${subject}]:-}" ]] || \
    fail "Commits ${commit_by_subject[${subject}]} and ${commit} share the subject '${subject}'; give each patch its own subject"
  commit_by_subject[${subject}]="${commit}"
done

declare -A used_files=()
commit_files=()
unmatched_commits=()
for index in "${!commits[@]}"; do
  subject="$(git -C "${LINUXCNC_DIR}" show -s --format=%s "${commits[index]}")"
  filename="${file_by_subject[${subject}]:-}"
  if [[ -n "${filename}" && -z "${used_files[${filename}]:-}" ]]; then
    used_files[${filename}]=1
    commit_files[index]="${filename}"
  else
    unmatched_commits+=("${index}")
  fi
done

unmatched_files=()
for filename in "${existing_patches[@]}"; do
  [[ -n "${used_files[${filename}]:-}" ]] || unmatched_files+=("${filename}")
done
if [[ ${#unmatched_files[@]} -gt 0 ]]; then
  [[ ${#unmatched_files[@]} -eq 1 && ${#unmatched_commits[@]} -eq 1 ]] || \
    fail "No commit has the subject of: ${unmatched_files[*]}; change one subject per refresh"
  # Only a reworded patch keeps its file: the diff must be unchanged, so a
  # patch dropped while another is added never hands over its number.
  file_id="$(git patch-id --stable <"${PATCH_DIR}/${unmatched_files[0]}" | \
    cut -d' ' -f1)"
  commit_id="$(git -C "${LINUXCNC_DIR}" show "${commits[unmatched_commits[0]]}" | \
    git patch-id --stable | cut -d' ' -f1)"
  [[ -n "${file_id}" && "${file_id}" == "${commit_id}" ]] || \
    fail "No commit has the subject of ${unmatched_files[0]}, and the one new commit changes different code; reword a subject and change a diff in separate refreshes, and delete a dropped patch and its series entry explicitly"
  commit_files[unmatched_commits[0]]="${unmatched_files[0]}"
  unmatched_commits=()
fi

next_number=$((highest_number + 1))
for index in "${unmatched_commits[@]}"; do
  ((next_number <= 9999)) || fail "No four-digit patch number is left"
  slug="$(git -C "${LINUXCNC_DIR}" show -s --format=%f "${commits[index]}")"
  # A new commit made by `git cherry-pick -x` is an upstream backport: it is
  # named after its upstream commit and takes no number.
  upstream="$(git -C "${LINUXCNC_DIR}" show -s --format=%B "${commits[index]}" | \
    sed -n 's/^(cherry picked from commit \([0-9a-f]\{40\}\))$/\1/p' | tail -n 1)"
  if [[ -n "${upstream}" ]]; then
    commit_files[index]="upstream-${upstream:0:9}-${slug}.patch"
    continue
  fi
  commit_files[index]="$(printf '%04d' "${next_number}")-${slug}.patch"
  next_number=$((next_number + 1))
done

readonly TEMP_DIR="$(mktemp -d)"
readonly OUTPUT_DIR="${TEMP_DIR}/patches"
readonly VERIFY_WORKTREE="${TEMP_DIR}/verify"
mkdir -p "${OUTPUT_DIR}"
worktree_added=false

cleanup() {
  if [[ "${worktree_added}" == true ]]; then
    git -C "${LINUXCNC_DIR}" worktree remove --force "${VERIFY_WORKTREE}" \
      >/dev/null 2>&1 || true
  fi
  rm -rf -- "${TEMP_DIR}"
}
trap cleanup EXIT

generated=()
for index in "${!commits[@]}"; do
  filename="${commit_files[index]}"
  # A fixed hash length keeps the index lines of an unchanged patch the same
  # whatever the size of the checkout's object store.
  git -C "${LINUXCNC_DIR}" format-patch --zero-commit --no-signature \
    --abbrev=7 --stdout -1 "${commits[index]}" >"${OUTPUT_DIR}/${filename}"
  generated+=("${OUTPUT_DIR}/${filename}")
done

git -C "${LINUXCNC_DIR}" worktree add --quiet --detach "${VERIFY_WORKTREE}" \
  "${BASE_REVISION}" >/dev/null
worktree_added=true
for patch in "${generated[@]}"; do
  GIT_COMMITTER_NAME="${COMMITTER_NAME}" \
    GIT_COMMITTER_EMAIL="${COMMITTER_EMAIL}" \
    git -C "${VERIFY_WORKTREE}" am --committer-date-is-author-date --keep-cr --keep-non-patch \
      "${patch}" >/dev/null || fail "Generated patch failed replay: $(basename -- "${patch}")"
done

source_tree="$(git -C "${LINUXCNC_DIR}" rev-parse HEAD^{tree})"
verified_tree="$(git -C "${VERIFY_WORKTREE}" rev-parse HEAD^{tree})"
[[ "${source_tree}" == "${verified_tree}" ]] || \
  fail "Generated patches do not reproduce the source branch tree"

source_tip="$(git -C "${LINUXCNC_DIR}" rev-parse HEAD)"
verified_tip="$(git -C "${VERIFY_WORKTREE}" rev-parse HEAD)"
if [[ "${source_tip}" != "${verified_tip}" ]]; then
  backup_branch="linuxcnc-ctrl/backups/refresh-$(date -u +%Y%m%dT%H%M%SZ)-$$"
  git -C "${LINUXCNC_DIR}" branch "${backup_branch}" "${source_tip}"
  git -C "${LINUXCNC_DIR}" reset --soft "${verified_tip}"
  echo "Pre-normalization tip retained as ${backup_branch}"
fi

for patch in "${generated[@]}"; do
  basename -- "${patch}"
done >"${OUTPUT_DIR}/series"
for patch in "${generated[@]}"; do
  mv -- "${patch}" "${PATCH_DIR}/$(basename -- "${patch}")"
done
mv -- "${OUTPUT_DIR}/series" "${PATCH_DIR}/series"

echo "Refreshed ${#generated[@]} patch files and normalized ${current_branch}"
