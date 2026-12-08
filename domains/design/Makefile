export PATH := $(HOME)/.elan/bin:$(HOME)/.local/bin:/opt/homebrew/opt/llvm/bin:/opt/homebrew/bin:/usr/local/bin:$(PATH)

LEAN        ?= $(shell command -v lean || echo $(HOME)/.elan/bin/lean)
LEANCHECKER ?= $(shell command -v leanchecker || echo $(HOME)/.elan/bin/leanchecker)
AUDITOR     ?= $(shell command -v auditor || echo $(HOME)/.local/bin/auditor)
PYTHON      ?= python3

.PHONY: all lean proto test audit domains-verify verify clean

all: lean

lean:
	@mkdir -p build/lean/Design
	$(LEAN) -DwarningAsError=true -o build/lean/Design/DesignTheory.olean theory/lean/Design/DesignTheory.lean
	LEAN_PATH=build/lean $(LEANCHECKER) Design.DesignTheory
	@! grep -Eq '\bsorry\b|\bnative_decide\b|\baxiom\b' theory/lean/Design/DesignTheory.lean
	@echo "LEAN_PROOFS_PASS (Design.DesignTheory: 12 theorems, 0 sorry, 0 axiom, leanchecker verified)"

proto:
	$(PYTHON) prototypes/design_proto.py

test: proto

audit:
	$(AUDITOR) scan -C . --bugs --strict

domains-verify:
	$(MAKE) -C domains/art clean verify
	$(MAKE) -C domains/music clean verify

verify: lean test domains-verify audit
	@echo "DESIGN_VERIFY_ALL_PASS"

clean:
	rm -rf build
	$(MAKE) -C domains/art clean
	$(MAKE) -C domains/music clean
