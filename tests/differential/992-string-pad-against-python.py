# rjust is padStart and ljust is padEnd; the default fill is a space on both
# sides.
print("start=" + "ab".rjust(5, "x"))
print("end=" + "ab".ljust(5, "x"))
print("defaultstart=" + "ab".rjust(5))
print("defaultend=" + "ab".ljust(5))
print("exact=" + "abc".rjust(3, "x"))
print("longer=" + "abcdef".rjust(3, "x"))
print("empty=" + "".rjust(3, "-"))
