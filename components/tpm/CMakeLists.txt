# Star Wars Episode I: The Phantom Menace (PSX), natively: tpm-decomp
# (https://github.com/esp-cpp/tpm-decomp, submodule tpm-decomp/), an
# emulator-SDK core: tpm.core, from sdk/ (tpm-decomp's runtime on psyz, and
# its translator, which makes the game's code from the player's own disc when
# the game starts), built by the top-level CMakeLists.txt with this
# component's menuconfig choices (Kconfig). The component itself is only
# those.
idf_component_register()
