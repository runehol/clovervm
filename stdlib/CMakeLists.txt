clovervm_add_native_module(_time
    SOURCES
        native_modules/time_module.c)

clovervm_add_native_module(_os
    SOURCES
        native_modules/os_module.c)

clovervm_add_native_module(_tempfile
    SOURCES
        native_modules/tempfile_module.c)

clovervm_add_native_module(_math
    SOURCES
        native_modules/math_module.c)

clovervm_add_native_module(_errno
    SOURCES
        native_modules/errno_module.c)

clovervm_add_native_module(_json
    SOURCES
        native_modules/json_module.c)

clovervm_add_native_module(_binascii
    SOURCES
        native_modules/binascii_module.c)

clovervm_add_native_module(_struct_ieee
    SOURCES
        native_modules/struct_ieee_module.c)
