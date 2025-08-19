
# 要编译的所有C文件
SRC = $(wildcard *.c)
PKG_CONFIG = pkg-config
CFLAGS = -fPIC -shared -I/nfs/home/yanyue/tools/qemu/include/qemu 
CFLAGS += $(shell $(PKG_CONFIG) --cflags glib-2.0)
CFLAGS += -I/nfs/home/yanyue/.local/include
LIBS = $(shell $(PKG_CONFIG) --libs glib-2.0) -L/nfs/home/yanyue/.local/lib -lcapstone


# 编译生成.so文件，前缀加上lib
lib%.so: %.c
	gcc $(CFLAGS) -o $@ $< $(LIBS)

# all = 所有 lib*.so
all: $(SRC:%.c=lib%.so)

clean:
	rm -f *.so compile_commands.json

# 生成compile_commands.json用于IDE支持
compile_commands.json: $(SRC)
	@echo '[' > compile_commands.json
	@first=true; for src in $(SRC); do \
		if [ "$$first" = "true" ]; then \
			first=false; \
		else \
			echo ',' >> compile_commands.json; \
		fi; \
		echo '{' >> compile_commands.json; \
		echo '  "directory": "'$(shell pwd)'",' >> compile_commands.json; \
		echo '  "command": "gcc $(CFLAGS) -c $$src $(LIBS)",' >> compile_commands.json; \
		echo '  "file": "'$(shell pwd)/$$src'"' >> compile_commands.json; \
		echo -n '}' >> compile_commands.json; \
	done
	@echo '' >> compile_commands.json
	@echo ']' >> compile_commands.json
	@echo "Generated compile_commands.json"

run:
	qemu-riscv64  -plugin ./libinsn.so,match=ecall -d plugin ~/tests/riscv_tests/hello

export LD_LIBRARY_PATH=/nfs/home/yanyue/.local/lib:$LD_LIBRARY_PATH
run_v3:
	LD_LIBRARY_PATH=/nfs/home/yanyue/.local/lib qemu-riscv64 -plugin ./libbranchtrace_v3.so,output=trace_v3.txt ./test_branch_asm