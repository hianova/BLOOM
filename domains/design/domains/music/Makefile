export PATH := $(HOME)/.elan/bin:$(HOME)/.local/bin:/opt/homebrew/opt/llvm/bin:/opt/homebrew/bin:/usr/local/bin:$(PATH)

LEAN        ?= $(shell command -v lean || echo $(HOME)/.elan/bin/lean)
LEANCHECKER ?= $(shell command -v leanchecker || echo $(HOME)/.elan/bin/leanchecker)

.PHONY: all lean test verify clean

all: lean

lean:
	@mkdir -p build/lean/Music
	$(LEAN) -DwarningAsError=true -o build/lean/Music/MusicTheory.olean theory/lean/Music/MusicTheory.lean
	LEAN_PATH=build/lean $(LEANCHECKER) Music.MusicTheory
	@! grep -Eq '\bsorry\b|\bnative_decide\b|\baxiom\b' theory/lean/Music/MusicTheory.lean
	@echo "LEAN_PROOFS_PASS (Music.MusicTheory: 8 theorems, 0 sorry, 0 axiom, leanchecker verified)"

test: lean

verify: lean

clean:
	rm -rf build
