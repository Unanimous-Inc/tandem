import math
def b(x): return "true" if x else "false"
print("pow-exact=" + b(2.0 ** 53 == 9007199254740992))
print("sqrt2=" + b(abs(math.sqrt(2) * math.sqrt(2) - 2) < 1e-15))
print("pi-cos=" + b(abs(math.cos(math.pi) + 1) < 1e-15))
print("log-e=" + b(math.log(math.e) == 1))
print("hypot=" + b(math.hypot(3, 4) == 5))
print("cbrt=" + b(abs(math.cbrt(27) - 3) < 1e-15))
print("expm1=" + b(abs(math.expm1(1) - (math.e - 1)) < 1e-15))
