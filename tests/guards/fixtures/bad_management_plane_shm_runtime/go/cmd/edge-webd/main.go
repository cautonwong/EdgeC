package main

import (
	"os"
	"path/filepath"
)

func main() { _, _ = os.Stat(filepath.Join("/dev", "shm")) }
