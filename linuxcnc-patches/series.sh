# Sourced by apply.sh and refresh.sh. Reads the ordered series file and the
# sources file, and commits the listed sources.
#
# The series file lists one patch filename per line, in application order.
# A filename starts with a four-digit number that identifies the patch for its
# whole life; the number does not imply order. An upstream backport is named
# upstream-<name>.patch instead and takes no number.

# read_series PATCH_DIR: sets series_files to the listed filenames, in order,
# after checking that every listed file exists, that numbers are unique, and
# that every patch file in PATCH_DIR is listed.
read_series() {
  local patch_dir="$1"
  local series_file="${patch_dir}/series"
  local line number
  local -A seen_numbers=()
  local -A listed=()

  [[ -f "${series_file}" ]] || fail "Missing patch series file: ${series_file}"
  series_files=()
  while IFS= read -r line || [[ -n "${line}" ]]; do
    if [[ "${line}" =~ ^([0-9]{4})-[^/]+\.patch$ ]]; then
      number="${BASH_REMATCH[1]}"
      [[ -z "${seen_numbers[${number}]:-}" ]] || \
        fail "Patch number ${number} is used by more than one series entry"
      seen_numbers[${number}]=1
    elif [[ ! "${line}" =~ ^upstream-[^/]+\.patch$ ]]; then
      fail "Series entry '${line}' is not a patch filename with a four-digit number or an upstream- prefix"
    fi
    [[ -f "${patch_dir}/${line}" ]] || fail "Series entry ${line} has no patch file"
    listed[${line}]=1
    series_files+=("${line}")
  done <"${series_file}"

  local patch
  for patch in "${patch_dir}"/*.patch; do
    [[ -e "${patch}" ]] || continue
    [[ -n "${listed[$(basename -- "${patch}")]:-}" ]] || \
      fail "Patch file $(basename -- "${patch}") is not listed in ${series_file}"
  done
}

# The commit that adds the files listed in the sources file. It follows the
# patch commits.
readonly SOURCES_SUBJECT="linuxcnc-ctrl: add sources kept outside the patch series"

# read_sources PATCH_DIR: sets source_files and source_targets from the
# optional sources file. Each line names a file of this repository and the
# path it takes in the LinuxCNC tree, both relative, separated by a space;
# empty lines and lines starting with # are ignored.
read_sources() {
  local patch_dir="$1"
  local sources_file="${patch_dir}/sources"
  local root line from to path
  local -A seen_targets=()

  source_files=()
  source_targets=()
  [[ -f "${sources_file}" ]] || return 0
  root="$(cd -- "${patch_dir}/.." && pwd)"
  while IFS= read -r line || [[ -n "${line}" ]]; do
    [[ -n "${line}" && "${line}" != \#* ]] || continue
    [[ "${line}" =~ ^([^[:space:]]+)\ ([^[:space:]]+)$ ]] || \
      fail "Sources entry '${line}' is not '<repository file> <LinuxCNC path>'"
    from="${BASH_REMATCH[1]}"
    to="${BASH_REMATCH[2]}"
    for path in "${from}" "${to}"; do
      [[ "${path}" != /* && "/${path}/" != */../* && "/${path}/" != */./* ]] || \
        fail "Sources entry '${line}' must use plain relative paths"
    done
    [[ -f "${root}/${from}" ]] || fail "Sources entry ${from} has no file"
    [[ -z "${seen_targets[${to}]:-}" ]] || \
      fail "LinuxCNC path ${to} is listed more than once in ${sources_file}"
    seen_targets[${to}]=1
    source_files+=("${root}/${from}")
    source_targets+=("${to}")
  done <"${sources_file}"
}

# commit_sources WORKTREE: adds the files read by read_sources to the
# LinuxCNC worktree as one commit whose identity and date are fixed by the
# commit before it, so the same inputs always give the same commit. A listed
# path that the patches already created is refused. Does nothing when no
# sources are listed.
commit_sources() {
  local worktree="$1"
  local index date

  [[ ${#source_files[@]} -gt 0 ]] || return 0
  for index in "${!source_files[@]}"; do
    [[ ! -e "${worktree}/${source_targets[index]}" ]] || \
      fail "LinuxCNC path ${source_targets[index]} from the sources file already exists after the patches"
    mkdir -p -- "$(dirname -- "${worktree}/${source_targets[index]}")"
    install -m 0644 -- "${source_files[index]}" "${worktree}/${source_targets[index]}"
  done
  git -C "${worktree}" add --force -- "${source_targets[@]}"
  date="$(git -C "${worktree}" show -s --format=%ad --date=raw HEAD)"
  GIT_AUTHOR_NAME="${COMMITTER_NAME}" GIT_AUTHOR_EMAIL="${COMMITTER_EMAIL}" \
    GIT_AUTHOR_DATE="${date}" GIT_COMMITTER_NAME="${COMMITTER_NAME}" \
    GIT_COMMITTER_EMAIL="${COMMITTER_EMAIL}" GIT_COMMITTER_DATE="${date}" \
    git -C "${worktree}" -c commit.gpgsign=false commit --quiet --no-verify \
      -m "${SOURCES_SUBJECT}" \
      -m "Copied from linuxcnc-ctrl by linuxcnc-patches/apply.sh as listed in linuxcnc-patches/sources. Change them there, not here."
}
