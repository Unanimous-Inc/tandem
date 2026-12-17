console.log("e0=" + Buffer.from("").toString("base64") + "|");
console.log("e1=" + Buffer.from("f").toString("base64"));
console.log("e2=" + Buffer.from("fo").toString("base64"));
console.log("e3=" + Buffer.from("foo").toString("base64"));
console.log("e4=" + Buffer.from("foob").toString("base64"));
console.log("uni=" + Buffer.from("héllo").toString("base64"));
console.log("bytes=" + Buffer.from("\u00fb\u00ff", "latin1").toString("base64"));
