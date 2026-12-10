idf_component_register(
    SRCS "mpu6050.cpp"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_i2c
    PRIV_REQUIRES log freertos
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
