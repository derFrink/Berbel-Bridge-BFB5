# PlatformIO pre-build script: create src/config.h from src/config.example.h
# on the first build, so a fresh checkout compiles. Edit src/config.h afterwards;
# it is never overwritten.
import os
import shutil

Import("env")  # noqa: F821 (provided by PlatformIO)

src_dir = env.subst("$PROJECT_SRC_DIR")  # noqa: F821
config = os.path.join(src_dir, "config.h")
example = os.path.join(src_dir, "config.example.h")

if not os.path.exists(config):
    shutil.copyfile(example, config)
    print("*** src/config.h was missing and has been created from config.example.h.")
    print("*** Enter your WiFi and MQTT settings there before flashing.")
