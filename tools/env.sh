# Source this before builds and tests. Set LYN_BLOOD_TOOLS to the folder that holds bin/blood, if it isn't on the PATH.
[ -n "$LYN_BLOOD_TOOLS" ] && PATH="$LYN_BLOOD_TOOLS/bin:$PATH" && export PATH
export BLOOD_CACHE_MAX_GB="${BLOOD_CACHE_MAX_GB:-3}"
