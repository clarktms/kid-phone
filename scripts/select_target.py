# Tell CMake which image this env is, before it chooses embedded files.
# The kid-phone env must clear the flag a previous adapter build set.
Import("env")
import os

adapter = env["PIOENV"] == "voip-adapter"
os.environ["APP_HW_ADAPTER"] = "1" if adapter else "0"
if adapter:
    os.environ["SDKCONFIG_DEFAULTS"] = "sdkconfig.defaults;sdkconfig.defaults.voip"
elif "SDKCONFIG_DEFAULTS" in os.environ:
    del os.environ["SDKCONFIG_DEFAULTS"]
print("build target %s (adapter %s)" % (env["PIOENV"], os.environ["APP_HW_ADAPTER"]))
