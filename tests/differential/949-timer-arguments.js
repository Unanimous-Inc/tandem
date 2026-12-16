setTimeout((a, b) => {
  console.log("two=[" + a + b + "]");
  setTimeout((a, b, c, d) => {
    console.log("four=[" + a + b + c + d + "]");
    setTimeout((a, b, c, d, e) => {
      console.log("five=[" + a + b + c + d + e + "]");
      setTimeout((...rest) => {
        console.log("seven=[" + rest.join("") + "]");
      }, 1, "a", "b", "c", "d", "e", "f", "g");
    }, 1, "a", "b", "c", "d", "e");
  }, 1, "a", "b", "c", "d");
}, 1, "a", "b");
