# Python prints bools as True and False, so the two comparison lines go through
# a helper that writes the same lowercase word Tandem writes: the answer, not
# the spelling of it, is what this compares.
b = lambda x: "true" if x else "false"
print("add=" + str(7 + 5))
print("sub=" + str(7 - 5))
print("mul=" + str(7 * 5))
print("order=" + str(2 + 3 * 4))
print("parens=" + str((2 + 3) * 4))
print("negative=" + str(0 - 7 + 5))
print("floor=" + str(7 // 2))
print("big=" + str(1000000 * 1000000))
print("cmp=" + b(7 > 5))
print("cmpeq=" + b(5 > 5))
print("min=" + str(min(4, 9)))
print("max=" + str(max(4, 9)))
print("abs=" + str(abs(0 - 4)))
