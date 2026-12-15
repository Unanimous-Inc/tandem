import math
print("pow-exact=" + str(2.0 ** 53 == 9007199254740992))
print("sqrt2=" + str(abs(math.sqrt(2) * math.sqrt(2) - 2) < 1e-15))
print("pi-cos=" + str(abs(math.cos(math.pi) + 1) < 1e-15))
print("log-e=" + str(math.log(math.e) == 1))
print("hypot=" + str(math.hypot(3, 4) == 5))
print("cbrt=" + str(round(math.cbrt(27)) == 3))
print("expm1=" + str(abs(math.expm1(1) - (math.e - 1)) < 1e-15))
