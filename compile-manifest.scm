;; Convert literal service declarations to garnet's boot format.
(use-modules (ice-9 match)
             (srfi srfi-1)
             (srfi srfi-13))

(define keys
  '(id scope uid gid mode ready start-ms stop-ms retries window-ms requires exec args))

(define (fields declaration)
  (match declaration
    (('service properties ...)
     (unless (and (every (lambda (p)
                           (match p
                             ((key _) (memq key keys))
                             (_ #f)))
                         properties)
                  (= (length properties) (length keys)))
       (error "expected the service fields" keys declaration))
     (map (lambda (key)
            (let ((values (filter (lambda (p) (eq? (car p) key)) properties)))
              (match values
                (((_ value)) value)
                (_ (error "missing or repeated service field" key)))))
          keys))
    (_ (error "expected a service declaration" declaration))))

(define (boot-field value)
  (let ((text (cond ((string? value) value)
                    ((symbol? value) (symbol->string value))
                    ((and (exact-integer? value) (>= value 0))
                     (number->string value))
                    (else (error "invalid manifest field" value)))))
    (when (string-any (lambda (character) (memv character '(#\nul #\tab #\newline #\return)))
                      text)
      (error "manifest fields cannot contain record separators" text))
    text))

(define (record declaration)
  (match (fields declaration)
    ((id scope uid gid mode ready start stop retries window requires exec args)
     (unless (and (list? requires) (every string? requires)
                  (list? args) (every string? args)
                  (string? exec))
       (error "expected a dependency list, executable path, and argument list" id))
     (when (any (lambda (name) (string-contains name ",")) requires)
       (error "dependency name contains a comma" id))
     (string-join
       (map boot-field
            (append (list id scope uid gid mode ready start stop retries window
                          (if (null? requires) "-" (string-join requires ",")) exec)
                    args))
       "\t"))))

(match (command-line)
  ((_ source)
   (let ((records
           (call-with-input-file source
             (lambda (input)
               (let loop ((rows '()))
                 (let ((form (read input)))
                   (if (eof-object? form)
                       (reverse rows)
                       (loop (cons (record form) rows)))))))))
     (display "garnet-v1\n")
     (for-each (lambda (row) (display row) (newline)) records)))
  (_ (display "usage: guile compile-manifest.scm services.scm\n"
              (current-error-port))
     (exit 2)))
