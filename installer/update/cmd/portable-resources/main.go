// 仅在打包时运行。直接生成 Go 链接器使用的 Windows x64 资源对象。
package main

import (
	"bytes"
	"log"
	"os"

	"github.com/tc-hib/winres"
	"github.com/tc-hib/winres/version"
)

func check(err error) {
	if err != nil {
		log.Fatal(err)
	}
}

func read(path string) []byte {
	data, err := os.ReadFile(path)
	check(err)
	return data
}

func main() {
	if len(os.Args) != 8 {
		log.Fatal("需要图标、清单、压缩包、版本号、构建号、原始文件名和输出路径")
	}
	icon, err := winres.LoadICO(bytes.NewReader(read(os.Args[1])))
	check(err)
	var resources winres.ResourceSet
	check(resources.SetIcon(winres.ID(1), icon))
	check(resources.Set(winres.RT_MANIFEST, winres.ID(1), winres.LCIDNeutral, read(os.Args[2])))
	// 与单文件入口 FindResource 使用的编号一致。
	check(resources.Set(winres.RT_RCDATA, winres.ID(204), winres.LCIDNeutral, read(os.Args[3])))

	var info version.Info
	check(info.Set(version.LangDefault, version.ProductName, "WWMM Remote"))
	check(info.Set(version.LangDefault, version.FileDescription, "WWMM Remote"))
	check(info.Set(version.LangDefault, version.OriginalFilename, os.Args[6]))
	info.SetProductVersion(os.Args[4])
	info.SetFileVersion(os.Args[4] + "." + os.Args[5])
	resources.SetVersionInfo(info)

	out, err := os.Create(os.Args[7])
	check(err)
	check(resources.WriteObject(out, winres.ArchAMD64))
	check(out.Close())
}
