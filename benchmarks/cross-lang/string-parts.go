package main

import (
	"fmt"
	"os"
	"strconv"
	"strings"
)

func main() {
	n := 10000000
	if len(os.Args) > 1 {
		n, _ = strconv.Atoi(os.Args[1])
	}
	var sb strings.Builder
	sb.Grow(n * 4)
	for i := 0; i < n; i++ {
		sb.WriteString("abcd")
	}
	joined := sb.String()
	var h uint64
	for i := 0; i < len(joined); i++ {
		h = (h*131 + uint64(joined[i])) % 4294967296
	}
	fmt.Printf("string-parts n=%d length=%d hash=%d\n", n, len(joined), h)
}
