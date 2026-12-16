# Sourced by apply.sh and refresh.sh. Reads the ordered series file.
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
