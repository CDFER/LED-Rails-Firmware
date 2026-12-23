import os

from SCons.Script import Import  # pylint: disable=import-error

Import("env", "projenv")  # pylint: disable=undefined-variable

FRAMEWORK_MARK = "framework-arduinoespressif32"


def _abs_path(env, path):
    if hasattr(path, "abspath"):
        return path.abspath
    return os.path.abspath(env.subst(str(path)))


# Windows caps a command line at 32767 characters. Framework SDK include paths
# share a long prefix, so they are passed as -iwithprefixbefore entries under one
# -iprefix. Unlike -iwithprefix, -iwithprefixbefore keeps -I search order.
def _include_flags(target, source, env, for_signature):
    paths = [_abs_path(env, p).replace("\\", "/") for p in env.get("CPPPATH", [])]
    sdk = [p for p in paths if FRAMEWORK_MARK in p]
    if len(sdk) < 2:
        return ["-I" + p for p in paths]

    prefix = os.path.commonpath(sdk).replace("\\", "/")
    flags = ["-iprefix", prefix + "/"]
    for p in paths:
        if FRAMEWORK_MARK in p:
            flags += ["-iwithprefixbefore", os.path.relpath(p, prefix).replace("\\", "/")]
        else:
            flags.append("-I" + p)
    return flags


for build_env in (env, projenv):  # pylint: disable=undefined-variable
    build_env.Replace(_CPPINCFLAGS=_include_flags)
