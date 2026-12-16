const showEncode = (label, text) => { console.log(label + "=" + encodeURI(text)); };
const showComponent = (label, text) => { console.log(label + "=" + encodeURIComponent(text)); };
const showDecode = (label, text) => {
  try { console.log(label + "=" + decodeURI(text)); } catch (e) { console.log(label + "=threw"); }
};
const showDecodeComponent = (label, text) => {
  try { console.log(label + "=" + decodeURIComponent(text)); } catch (e) { console.log(label + "=threw"); }
};

showComponent("emoji", "👍");
showComponent("rupee", "₹");
showComponent("accent", "é");
showEncode("reserved-uri", ";/?:@&=+$,#");
showComponent("reserved-component", ";/?:@&=+$,#");
showEncode("brackets-uri", "[]");
showComponent("brackets-component", "[]");
showEncode("marks-uri", "-_.!~*()'");
showComponent("marks-component", "-_.!~*()'");
showComponent("space", "a b");
showComponent("query", "react=👍&user=a b&x=1");
showDecodeComponent("roundtrip", encodeURIComponent("-_.!~*()'"));
showDecodeComponent("roundtrip-unicode", encodeURIComponent("👍 ₹ é"));
showDecode("dec-uri-reserved", "%2C%3B%3F");
showDecodeComponent("dec-component-reserved", "%2C%3B%3F");
showDecode("dec-lower-hex", "%3f");
showDecodeComponent("dec-nested", "%2541");
showDecodeComponent("dec-plain", "%41%42");
showDecodeComponent("dec-4byte", "%F0%9F%91%8D");
showDecodeComponent("bad-percent", "%");
showDecodeComponent("bad-truncated", "%E0%A4%A");
showDecodeComponent("bad-nonhex", "%ZZ");
showDecodeComponent("bad-octet", "%FF");
showDecodeComponent("bad-overlong", "%C0%80");
showDecodeComponent("bad-continuation", "%C3%28");
showDecodeComponent("bad-surrogate", "%ED%A0%80");
showDecodeComponent("bad-range", "%F4%90%80%80");
showDecode("bad-uri", "%FF");
