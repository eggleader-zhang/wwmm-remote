package main

import (
	"os"

	"github.com/eggleader-zhang/wwmm-remote/network/internal/agent"
)

func main() {
	pipe := agent.Pipe{In: os.Stdin, Out: os.Stdout}
	_ = pipe.Run()
}
