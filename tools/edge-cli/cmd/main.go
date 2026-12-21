package main

import (
	"flag"
	"fmt"
	"os"
	"strings"

	"edge-cli/internal/dds"
	"edge-cli/internal/linter"
	"edge-cli/internal/migrate"
	"edge-cli/internal/scaffold"
)

const Version = "1.0.0"

// parseInterspersed parses flags before or after positional arguments while
// keeping space-separated flag values with their flag. The stdlib flag package
// stops at the first positional argument, so collecting only "-" tokens used
// to drop values such as `--dir path` and fail with a missing flag argument.
func parseInterspersed(fs *flag.FlagSet, args []string) ([]string, error) {
	var flagArgs, positional []string
	for i := 0; i < len(args); i++ {
		arg := args[i]
		if arg == "--" {
			positional = append(positional, args[i+1:]...)
			break
		}
		if len(arg) < 2 || arg[0] != '-' {
			positional = append(positional, arg)
			continue
		}
		flagArgs = append(flagArgs, arg)
		name := strings.TrimPrefix(arg, "-")
		name = strings.TrimPrefix(name, "-")
		if name == "" || strings.Contains(name, "=") {
			continue
		}
		f := fs.Lookup(name)
		if f == nil {
			continue
		}
		if bf, ok := f.Value.(interface{ IsBoolFlag() bool }); ok && bf.IsBoolFlag() {
			continue
		}
		if i+1 < len(args) {
			i++
			flagArgs = append(flagArgs, args[i])
		}
	}
	if err := fs.Parse(flagArgs); err != nil {
		return nil, err
	}
	return positional, nil
}

func printUsage() {
	fmt.Printf(`EdgeOS Developer Experience Tool (edge-cli) v%s
Industrial Scaffold, Driver Generation, Contract Linter & Migration Wizard

Usage:
  edge-cli <command> [arguments]

Commands:
  create-product <name>       Create an isolated EdgeOS product scaffold
  create-driver <name>        Create an EdgeOS peripheral driver & binding template
  lint-contract <file.yaml>   Lint & validate an EdgeOS contract YAML file
  migrate [--dir=<path>]      Scan and auto-migrate legacy SDK headers and contract schemas
  dds <subcommand>            DDS diagnostics (currently simulated sample data, not live)
  version                     Display edge-cli version
  help                        Show help message

Flags:
  --base <dir>                Base project root directory (default: ".")
  --dir <dir>                 Target directory to migrate (default: ".")
  --type <type>               Driver type (serial, tcp, can, custom; default: "serial")
  --protocol <protocol>       Driver protocol (modbus, dlt645, iec104, custom; default: "custom")
  --strict                    Treat linter warnings as errors
  --fix                       Automatically apply migration fixes to files

Examples:
  edge-cli create-product microgrid_gateway
  edge-cli create-driver inverter_sunspec --type=tcp --protocol=modbus
  edge-cli lint-contract contracts/products/iems_v5.yaml --strict
  edge-cli migrate --dir=examples/custom_driver --fix
`, Version)
}

func main() {
	os.Exit(run(os.Args))
}

func run(args []string) int {
	if len(args) < 2 {
		printUsage()
		return 1
	}

	cmd := args[1]

	switch cmd {
	case "version", "--version", "-v":
		fmt.Printf("edge-cli version %s (EdgeOS Clean Architecture Suite)\n", Version)
		return 0

	case "help", "--help", "-h":
		printUsage()
		return 0

	case "create-product":
		fs := flag.NewFlagSet("create-product", flag.ExitOnError)
		baseDir := fs.String("base", ".", "Base project root directory")
		nonFlagArgs, _ := parseInterspersed(fs, args[2:])

		if len(nonFlagArgs) < 1 {
			fmt.Fprintf(os.Stderr, "Error: missing product name\nUsage: edge-cli create-product <name> [--base=<dir>]\n")
			return 1
		}
		prodName := nonFlagArgs[0]
		err := scaffold.CreateProduct(scaffold.ProductOptions{
			Name:    prodName,
			BaseDir: *baseDir,
		})
		if err != nil {
			fmt.Fprintf(os.Stderr, "❌ Error creating product '%s': %v\n", prodName, err)
			return 1
		}

	case "create-driver":
		fs := flag.NewFlagSet("create-driver", flag.ExitOnError)
		baseDir := fs.String("base", ".", "Base project root directory")
		drvType := fs.String("type", "serial", "Driver type (serial, tcp, can, custom)")
		protocol := fs.String("protocol", "custom", "Protocol (modbus, dlt645, iec104, custom)")
		nonFlagArgs, _ := parseInterspersed(fs, args[2:])

		if len(nonFlagArgs) < 1 {
			fmt.Fprintf(os.Stderr, "Error: missing driver name\nUsage: edge-cli create-driver <name> [--type=<type>] [--protocol=<protocol>]\n")
			return 1
		}
		drvName := nonFlagArgs[0]
		err := scaffold.CreateDriver(scaffold.DriverOptions{
			Name:     drvName,
			Type:     *drvType,
			Protocol: *protocol,
			BaseDir:  *baseDir,
		})
		if err != nil {
			fmt.Fprintf(os.Stderr, "❌ Error creating driver '%s': %v\n", drvName, err)
			return 1
		}

	case "lint-contract":
		fs := flag.NewFlagSet("lint-contract", flag.ExitOnError)
		baseDir := fs.String("base", ".", "Base project root directory")
		strict := fs.Bool("strict", false, "Treat warnings as errors")
		nonFlagArgs, _ := parseInterspersed(fs, args[2:])

		if len(nonFlagArgs) < 1 {
			fmt.Fprintf(os.Stderr, "Error: missing YAML file path\nUsage: edge-cli lint-contract <file.yaml> [--strict]\n")
			return 1
		}
		yamlPath := nonFlagArgs[0]
		result, err := linter.LintContractFile(yamlPath, *baseDir)
		if err != nil {
			fmt.Fprintf(os.Stderr, "❌ Error reading '%s': %v\n", yamlPath, err)
			return 1
		}

		fmt.Printf("🔍 Linting Contract: %s\n", yamlPath)
		for _, diag := range result.Diagnostics {
			fmt.Printf("  • %s\n", diag.String())
		}

		if result.ErrorCount > 0 || (*strict && result.WarnCount > 0) {
			fmt.Printf("❌ Lint FAILED: %d errors, %d warnings\n", result.ErrorCount, result.WarnCount)
			return 1
		}
		fmt.Printf("✅ Lint PASSED: 0 errors, %d warnings\n", result.WarnCount)

	case "migrate":
		fs := flag.NewFlagSet("migrate", flag.ExitOnError)
		dir := fs.String("dir", ".", "Target directory to scan and migrate")
		fix := fs.Bool("fix", false, "Automatically apply migration changes")
		verbose := fs.Bool("verbose", false, "Verbose output")
		_, _ = parseInterspersed(fs, args[2:])

		res, err := migrate.RunMigration(migrate.MigrateOptions{
			TargetDir: *dir,
			Fix:       *fix,
			Verbose:   *verbose,
		})
		if err != nil {
			fmt.Fprintf(os.Stderr, "❌ Migration error: %v\n", err)
			return 1
		}
		migrate.PrintReport(res, *fix)

	case "dds":
		if len(args) < 3 {
			fmt.Printf(`Usage: edge-cli dds <subcommand> [flags]

NOTE: DDS diagnostics currently emit SIMULATED sample data, not live discovery/capture.

Subcommands:
  discovery [--format=table|json]   SIMULATED sample participants & partitions (not live)
  stats                             SIMULATED RTPS sample traffic, latency & loss (not live)
  dump --topic=<name> [--count=N]   SIMULATED sample RTPS CDR packets (not live)
  pcap --output=<file.pcap>         Write SIMULATED sample RTPS packets (not live)
`)
			return 1
		}
		subCmd := args[2]
		switch subCmd {
		case "discovery":
			fs := flag.NewFlagSet("dds discovery", flag.ExitOnError)
			format := fs.String("format", "table", "Output format (table or json)")
			_, _ = parseInterspersed(fs, args[3:])
			out, err := dds.RunDiscovery(*format)
			if err != nil {
				fmt.Fprintf(os.Stderr, "❌ DDS Discovery error: %v\n", err)
				return 1
			}
			fmt.Print(out)

		case "stats":
			out, err := dds.RunStats()
			if err != nil {
				fmt.Fprintf(os.Stderr, "❌ DDS Stats error: %v\n", err)
				return 1
			}
			fmt.Print(out)

		case "dump":
			fs := flag.NewFlagSet("dds dump", flag.ExitOnError)
			topic := fs.String("topic", "edgeos/telemetry/yc", "Topic to snoop")
			count := fs.Int("count", 5, "Number of packets to dump")
			_, _ = parseInterspersed(fs, args[3:])
			out, err := dds.RunDump(*topic, *count)
			if err != nil {
				fmt.Fprintf(os.Stderr, "❌ DDS Dump error: %v\n", err)
				return 1
			}
			fmt.Print(out)

		case "pcap":
			fs := flag.NewFlagSet("dds pcap", flag.ExitOnError)
			outFile := fs.String("output", "rtps_trace.pcap", "Output PCAP filename")
			count := fs.Int("count", 10, "Number of packets to capture")
			_, _ = parseInterspersed(fs, args[3:])
			err := dds.GeneratePCAP(*outFile, *count)
			if err != nil {
				fmt.Fprintf(os.Stderr, "❌ DDS PCAP capture error: %v\n", err)
				return 1
			}
			fmt.Printf("⚠️ SIMULATED RTPS sample PCAP written (NOT LIVE capture): %s (%d synthetic packets)\n", *outFile, *count)

		default:
			fmt.Fprintf(os.Stderr, "Unknown DDS subcommand: '%s'\n", subCmd)
			return 1
		}

	default:
		fmt.Fprintf(os.Stderr, "Unknown command: '%s'\n", cmd)
		printUsage()
		return 1
	}

	return 0
}
