// N-body: the five-body solar-system integration. JS twin.
const PI = 3.141592653589793;
const SOLAR_MASS = 4 * PI * PI;
const DAYS_PER_YEAR = 365.24;
class Body {
  constructor(x, y, z, vx, vy, vz, mass) {
    this.x = x; this.y = y; this.z = z;
    this.vx = vx; this.vy = vy; this.vz = vz;
    this.mass = mass;
  }
}
function solarSystem() {
  const b = [
    new Body(0, 0, 0, 0, 0, 0, SOLAR_MASS),
    new Body(4.841431442464721, -1.1603200440274284, -0.10362204447112311,
      0.001660076642744037 * DAYS_PER_YEAR, 0.007699011184197404 * DAYS_PER_YEAR,
      -0.0000690460016972063 * DAYS_PER_YEAR, 0.0009547919384243266 * SOLAR_MASS),
    new Body(8.34336671824458, 4.124798564124305, -0.4035234171143214,
      -0.002767425107268624 * DAYS_PER_YEAR, 0.004998528012349172 * DAYS_PER_YEAR,
      0.000023041729757376393 * DAYS_PER_YEAR, 0.0002858859806661308 * SOLAR_MASS),
    new Body(12.894369562139131, -15.111151401698631, -0.22330757889265573,
      0.002964601375647616 * DAYS_PER_YEAR, 0.0023784717395948095 * DAYS_PER_YEAR,
      -0.000029658956854023756 * DAYS_PER_YEAR, 0.00004366244043351563 * SOLAR_MASS),
    new Body(15.379697114850917, -25.919314609987964, 0.17925877295037118,
      0.0026806777249038932 * DAYS_PER_YEAR, 0.001628241700382423 * DAYS_PER_YEAR,
      -0.00009515922545197159 * DAYS_PER_YEAR, 0.000051513890204661145 * SOLAR_MASS),
  ];
  let px = 0, py = 0, pz = 0;
  for (let i = 0; i < 5; i++) {
    px += b[i].vx * b[i].mass; py += b[i].vy * b[i].mass; pz += b[i].vz * b[i].mass;
  }
  b[0].vx = -px / SOLAR_MASS; b[0].vy = -py / SOLAR_MASS; b[0].vz = -pz / SOLAR_MASS;
  return b;
}
function advance(b, dt) {
  for (let i = 0; i < 5; i++) {
    const bi = b[i];
    for (let j = i + 1; j < 5; j++) {
      const bj = b[j];
      const dx = bi.x - bj.x, dy = bi.y - bj.y, dz = bi.z - bj.z;
      const d2 = dx * dx + dy * dy + dz * dz;
      const mag = dt / (d2 * Math.sqrt(d2));
      bi.vx -= dx * bj.mass * mag; bi.vy -= dy * bj.mass * mag; bi.vz -= dz * bj.mass * mag;
      bj.vx += dx * bi.mass * mag; bj.vy += dy * bi.mass * mag; bj.vz += dz * bi.mass * mag;
    }
  }
  for (let i = 0; i < 5; i++) {
    const bi = b[i];
    bi.x += dt * bi.vx; bi.y += dt * bi.vy; bi.z += dt * bi.vz;
  }
}
function energy(b) {
  let e = 0;
  for (let i = 0; i < 5; i++) {
    const bi = b[i];
    e += 0.5 * bi.mass * (bi.vx * bi.vx + bi.vy * bi.vy + bi.vz * bi.vz);
    for (let j = i + 1; j < 5; j++) {
      const bj = b[j];
      const dx = bi.x - bj.x, dy = bi.y - bj.y, dz = bi.z - bj.z;
      e -= bi.mass * bj.mass / Math.sqrt(dx * dx + dy * dy + dz * dz);
    }
  }
  return e;
}
const steps = process.argv.length > 2 ? parseInt(process.argv[2], 10) : 2000000;
const bodies = solarSystem();
for (let i = 0; i < steps; i++) advance(bodies, 0.01);
console.log("nbody steps=" + steps + " energy1e9=" + Math.round(energy(bodies) * 1000000000));
