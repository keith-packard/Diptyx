Import("env")
import os

# After each build, write merged.bin, the full image flashed at 0x0: the bootloader, the
# partition table, the app, and the assets partition's littlefs image built from data/.
#
# The platform builds littlefs.bin only for its buildfs and uploadfs targets, so a build in a
# fresh build directory once failed here for want of it. The image is now a dependency of the
# app. It is made from the files in data/, listed one by one: the platform's builder takes the
# directory, whose scanned contents SCons caches, so removing a file from data/ broke the build.
# For buildfs and uploadfs the platform builds the image itself; defining it here as well would
# clash.
FS_TARGETS = {"buildfs", "uploadfs", "uploadfsota"}
if not FS_TARGETS & set(COMMAND_LINE_TARGETS):
    fs_image = os.path.join("$BUILD_DIR", "${ESP32_FS_IMAGE_NAME}.bin")
    # The platform's builder works out the image's size, page, and block from the partition
    # table as it emits its target; ask it to, for the same mklittlefs command.
    env["BUILDERS"]["DataToBin"].emitter([env.File(fs_image)], [env.Dir("$PROJECT_DATA_DIR")], env)
    data_dir = env.subst("$PROJECT_DATA_DIR")
    data_files = sorted(os.path.join(root, name) for root, dirs, files in os.walk(data_dir) for name in files)
    image = env.Command(fs_image, data_files, env.VerboseAction(
        '"$MKFSTOOL" -c "$PROJECT_DATA_DIR" -s $FS_SIZE -p $FS_PAGE -b $FS_BLOCK $TARGET',
        "Building FS image from data/ to $TARGET"))
    env.Depends("$BUILD_DIR/${PROGNAME}.bin", image)

merge_cmd = (
    '"$PYTHONEXE" "$PROJECT_PACKAGES_DIR/tool-esptoolpy/esptool.py" '
    '--chip esp32s3 merge_bin -o "$BUILD_DIR/merged.bin" '
    '--flash_mode dio --flash_freq 80m --flash_size 16MB '
    '0x0 "$BUILD_DIR/bootloader.bin" '
    '0x8000 "$BUILD_DIR/partitions.bin" '
    '0x10000 "$BUILD_DIR/${PROGNAME}.bin" '
    '0x910000 "$BUILD_DIR/littlefs.bin"'
)
env.AddPostAction(
    "$BUILD_DIR/${PROGNAME}.bin",
    env.VerboseAction(merge_cmd, "Merging binaries into merged.bin")
)
