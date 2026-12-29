package main

import (
	"fmt"
	"os"
	"strconv"
	"strings"
)

func main() {
	n := 1000000
	if len(os.Args) > 1 {
		n, _ = strconv.Atoi(os.Args[1])
	}
	xs := make([]int64, n)
	var s uint64 = 12345
	for i := 0; i < n; i++ {
		s = (s * 16807) % 2147483647
		xs[i] = int64(s % 1000003)
	}
	kept := make([]int64, 0, n/4)
	for _, x := range xs {
		m := x*3 + 1
		if m%7 == 0 {
			kept = append(kept, m)
		}
	}
	var sb strings.Builder
	var sum int64
	for i, x := range kept {
		if i > 0 {
			sb.WriteByte(',')
		}
		sb.WriteString(strconv.FormatInt(x, 10))
		sum += x
	}
	joined := sb.String()
	var h uint64
	for i := 0; i < len(joined); i++ {
		h = (h*131 + uint64(joined[i])) % 4294967296
	}
	fmt.Printf("collection n=%d kept=%d sum=%d length=%d hash=%d\n", n, len(kept), sum, len(joined), h)
}
