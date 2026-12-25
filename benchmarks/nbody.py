"""N-body: the five-body solar-system integration.

The Python twin of benchmarks/nbody.tdm and .c. The bodies are lists in the
order x, y, z, vx, vy, vz, mass, which is the usual Python shape for this
benchmark; the arithmetic order matches the other two.

    python3 benchmarks/nbody.py [steps]
"""

import math
import os
import sys
import time

PI = 3.141592653589793
SOLAR_MASS = 4 * PI * PI
DAYS_PER_YEAR = 365.24


def solar_system():
    bodies = [
        [0.0, 0.0, 0.0, 0.0, 0.0, 0.0, SOLAR_MASS],
        [4.841431442464721, -1.1603200440274284, -0.10362204447112311,
         0.001660076642744037 * DAYS_PER_YEAR,
         0.007699011184197404 * DAYS_PER_YEAR,
         -0.0000690460016972063 * DAYS_PER_YEAR,
         0.0009547919384243266 * SOLAR_MASS],
        [8.34336671824458, 4.124798564124305, -0.4035234171143214,
         -0.002767425107268624 * DAYS_PER_YEAR,
         0.004998528012349172 * DAYS_PER_YEAR,
         0.000023041729757376393 * DAYS_PER_YEAR,
         0.0002858859806661308 * SOLAR_MASS],
        [12.894369562139131, -15.111151401698631, -0.22330757889265573,
         0.002964601375647616 * DAYS_PER_YEAR,
         0.0023784717395948095 * DAYS_PER_YEAR,
         -0.000029658956854023756 * DAYS_PER_YEAR,
         0.00004366244043351563 * SOLAR_MASS],
        [15.379697114850917, -25.919314609987964, 0.17925877295037118,
         0.0026806777249038932 * DAYS_PER_YEAR,
         0.001628241700382423 * DAYS_PER_YEAR,
         -0.00009515922545197159 * DAYS_PER_YEAR,
         0.000051513890204661145 * SOLAR_MASS],
    ]
    px = py = pz = 0.0
    for b in bodies:
        px += b[3] * b[6]
        py += b[4] * b[6]
        pz += b[5] * b[6]
    bodies[0][3] = -px / SOLAR_MASS
    bodies[0][4] = -py / SOLAR_MASS
    bodies[0][5] = -pz / SOLAR_MASS
    return bodies


def advance(bodies, dt):
    n = len(bodies)
    for i in range(n):
        bi = bodies[i]
        for j in range(i + 1, n):
            bj = bodies[j]
            dx = bi[0] - bj[0]
            dy = bi[1] - bj[1]
            dz = bi[2] - bj[2]
            d2 = dx * dx + dy * dy + dz * dz
            mag = dt / (d2 * math.sqrt(d2))
            bi[3] -= dx * bj[6] * mag
            bi[4] -= dy * bj[6] * mag
            bi[5] -= dz * bj[6] * mag
            bj[3] += dx * bi[6] * mag
            bj[4] += dy * bi[6] * mag
            bj[5] += dz * bi[6] * mag
    for b in bodies:
        b[0] += dt * b[3]
        b[1] += dt * b[4]
        b[2] += dt * b[5]


def energy(bodies):
    n = len(bodies)
    e = 0.0
    for i in range(n):
        bi = bodies[i]
        e += 0.5 * bi[6] * (bi[3] * bi[3] + bi[4] * bi[4] + bi[5] * bi[5])
        for j in range(i + 1, n):
            bj = bodies[j]
            dx = bi[0] - bj[0]
            dy = bi[1] - bj[1]
            dz = bi[2] - bj[2]
            e -= bi[6] * bj[6] / math.sqrt(dx * dx + dy * dy + dz * dz)
    return e


def scale_energy(e):
    return math.floor(e * 1000000000.0 + 0.5)


def main():
    steps = int(sys.argv[1]) if len(sys.argv) > 1 else 2000000

    bodies = solar_system()
    initial = [row[:] for row in bodies]
    assert scale_energy(energy(bodies)) == -169075164

    reps = int(os.environ.get("BENCH_REPEAT", "1"))
    t0 = time.perf_counter()
    for rep in range(reps):
        if rep > 0:
            for i in range(len(bodies)):
                bodies[i][:] = initial[i]
        for _ in range(steps):
            advance(bodies, 0.01)
    ms = (time.perf_counter() - t0) * 1000.0

    print(f"nbody steps={steps} energy1e9={scale_energy(energy(bodies))}")
    print(f"elapsed: {ms:.3f} ms")


if __name__ == "__main__":
    main()
