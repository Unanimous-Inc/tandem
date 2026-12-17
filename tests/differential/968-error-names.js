try {
  String.fromCodePoint(1114112);
  console.log("threw=no");
} catch (e) {
  console.log("threw=yes");
  console.log("name=" + String(e.name));
  console.log("message=" + String(e.message));
}
console.log("after=0");
