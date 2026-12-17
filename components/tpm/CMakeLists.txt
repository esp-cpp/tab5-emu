# Star Wars Episode I: The Phantom Menace (PSX), natively: tpm-decomp
# (https://github.com/esp-cpp/tpm-decomp, submodule tpm-decomp/), an
# emulator-SDK core: tpm.core, from sdk/ (your executable, statically
# recompiled to C at configure time, with tpm-decomp's runtime on psyz),
# built by the top-level CMakeLists.txt with this component's menuconfig
# choices (Kconfig: your disc image's path, ...). The component itself is
# only those.
idf_component_register()
