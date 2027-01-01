;;; kirx-mode.el --- kirx を書くためのメジャーモード -*- lexical-binding: t; -*-

;; SPDX-License-Identifier: MIT OR Apache-2.0

;;; Commentary:

;; `.kirx' のファイルのための小さなメジャーモード。コメント・文字列・キーワードの色付けと、
;; Eglot で `kirx lsp' を使う設定をする。補完・定義へ移動・リネーム・整形などは Eglot
;; （言語サーバー）が受け持つ。
;;
;; 使い方は README.md を参照。

;;; Code:

(defgroup kirx nil
  "The kirx programming language."
  :group 'languages)

(defcustom kirx-indent-offset 4
  "字下げの幅（kirx fmt と同じ 4）。"
  :type 'integer
  :group 'kirx)

(defconst kirx-keywords
  '("as" "async" "auto" "await" "break" "case" "class" "const" "continue" "cpp"
    "default" "defer" "drop" "else" "enum" "escaping" "extern" "fn" "for" "if"
    "impl" "import" "in" "init" "interface" "match" "noalloc" "operator" "override"
    "panic" "part" "private" "protected" "pub" "public" "ref" "return" "self"
    "shared" "static" "struct" "super" "this" "unique" "unsafe" "virtual" "weak"
    "while")
  "kirx の色付けに使うキーワード。")

(defconst kirx-builtin-types
  '("void" "bool" "char" "string" "int" "uint" "float" "double"
    "i8" "i16" "i32" "i64" "isize" "u8" "u16" "u32" "u64" "usize" "f32" "f64"
    "List" "Slice" "Span" "Map" "Set" "Result" "Mutex" "Atomic" "Channel")
  "kirx の組み込みの型。")

(defconst kirx-font-lock-keywords
  `((,(regexp-opt kirx-keywords 'symbols) . font-lock-keyword-face)
    (,(regexp-opt kirx-builtin-types 'symbols) . font-lock-type-face)
    (,(regexp-opt '("true" "false" "null") 'symbols) . font-lock-constant-face)
    ("\\_<\\(?:struct\\|class\\|interface\\|enum\\|impl\\)\\s-+\\([A-Za-z_][A-Za-z0-9_]*\\)"
     1 font-lock-type-face)
    ("\\_<fn\\s-+\\([A-Za-z_][A-Za-z0-9_]*\\)" 1 font-lock-function-name-face)
    ("\\_<\\([A-Za-z_][A-Za-z0-9_]*\\)\\s-*(" 1 font-lock-function-name-face)
    ("\\_<[A-Z][A-Za-z0-9_]*\\_>" . font-lock-type-face))
  "kirx の色付けの規則。")

(defvar kirx-mode-syntax-table
  (let ((table (make-syntax-table)))
    ;; `//' の行コメントと、入れ子にできる `/* ... */'
    (modify-syntax-entry ?/ ". 124b" table)
    (modify-syntax-entry ?* ". 23n" table)
    (modify-syntax-entry ?\n "> b" table)
    (modify-syntax-entry ?_ "_" table)
    (modify-syntax-entry ?\' "\"" table)
    table)
  "kirx-mode の構文表。")

(defun kirx-indent-line ()
  "今の行を、括弧の深さに合わせて字下げする。"
  (interactive)
  (let* ((depth (save-excursion
                  (back-to-indentation)
                  (car (syntax-ppss))))
         (closing (save-excursion
                    (back-to-indentation)
                    (looking-at-p "[]})]")))
         (column (* kirx-indent-offset (max 0 (if closing (1- depth) depth)))))
    (if (<= (current-column) (current-indentation))
        (indent-line-to column)
      (save-excursion (indent-line-to column)))))

;;;###autoload
(define-derived-mode kirx-mode prog-mode "kirx"
  "kirx を書くためのメジャーモード。"
  :syntax-table kirx-mode-syntax-table
  (setq-local comment-start "// ")
  (setq-local comment-end "")
  (setq-local comment-start-skip "//+\\s-*")
  (setq-local indent-line-function #'kirx-indent-line)
  (setq-local indent-tabs-mode nil)
  (setq-local font-lock-defaults '(kirx-font-lock-keywords)))

;;;###autoload
(add-to-list 'auto-mode-alist '("\\.kirx\\'" . kirx-mode))

(with-eval-after-load 'eglot
  (add-to-list 'eglot-server-programs '(kirx-mode "kirx" "lsp")))

(provide 'kirx-mode)

;;; kirx-mode.el ends here
