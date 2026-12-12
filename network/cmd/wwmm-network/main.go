package main

import (
	"github.com/eggleader-zhang/wwmm-remote/network/internal/agent"
	"os"
)

func main() { pipe := agent.Pipe{In: os.Stdin, Out: os.Stdout}; pipe.Run() }
