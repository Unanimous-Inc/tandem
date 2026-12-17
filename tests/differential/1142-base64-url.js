console.log("url=" + Buffer.from("héllo").toString("base64url"));
console.log("plain=" + Buffer.from("héllo").toString("base64"));
const u = Buffer.from("héllo").toString("base64url");
console.log("rt=" + (Buffer.from(u, "base64url").toString("utf8") === "héllo"));
