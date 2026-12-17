# The same readings of a string, in code points: python's len and find are the
# model Tandem implements, so both sides print the same numbers and node (which
# counts UTF-16 units) does not.
print("emoji-len=" + str(len("😀")))
print("mixed-len=" + str(len("😀a")))
print("ascii-len=" + str(len("abc")))
print("index=" + str("😀a".find("a")))
print("lastindex=" + str("a😀a".rfind("a")))
print("find=" + str("a😀a".find("😀")))
print("missing=" + str("abc".find("z")))
