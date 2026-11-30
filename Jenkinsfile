pipeline {
    parameters {
        choice(name: 'ARCHITECTURE_FILTER', choices: ['all', 'amd64', 'i386'], description: 'Run on specific architecture')
    }
    agent none
    options {
        buildDiscarder(logRotator(numToKeepStr: '10', artifactNumToKeepStr: '5'))
    }
    stages {
        stage('Check Branch Name') {
            steps {
                script {
                    if (env.BRANCH_NAME.startsWith('vendor/')) {
                        currentBuild.result = 'NOT_BUILT'
                        error('Skipping build for vendor branch')
                    }
                }
            }
        }
        stage('BuildAndTest') {
            matrix {
                axes {
                    axis {
                        name 'ARCHITECTURE'
                        values 'amd64', 'i386'
                    }
                }
                stages {
                    stage('Build') {
                        when {
                            anyOf {
                                expression { params.ARCHITECTURE_FILTER == 'all' }
                                expression { params.ARCHITECTURE_FILTER == env.ARCHITECTURE }
                            }
                        }
                        steps {
                            // Declarative evaluates every options {} argument
                            // while it builds the pipeline model, before any
                            // matrix cell binds its axis, so a stage option of
                            // lock("...${ARCHITECTURE}") anywhere in the matrix
                            // throws MissingPropertyException at startup.
                            // Take the lock and then the agent as steps, which
                            // run once the axis value is set, so a build holds
                            // no executor while it waits for the lock.
                            script {
                                def arch = env.ARCHITECTURE
                                lock(resource: "midnightbsd-src-${arch}") {
                                    node("${arch} && bsd") {
                                        checkout scm
                                        withEnv(["MAKEOBJDIRPREFIX=${env.WORKSPACE}/obj",
                                                 "DESTDIR=${env.WORKSPACE}/destdir/${arch}"]) {
                                            try {
                                                buildAndTest(arch)
                                            } finally {
                                                sh 'rm -rf "${DESTDIR}" "${MAKEOBJDIRPREFIX}"'
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

// Runs on the agent with MAKEOBJDIRPREFIX and DESTDIR set.
def buildAndTest(String arch) {
    stage('Prepare') {
        echo "Prepare for ${arch}"
        sh 'mkdir -p "${MAKEOBJDIRPREFIX}"'
        sh 'rm -rf "${DESTDIR}"'
        sh 'mkdir -p "${DESTDIR}"'
        sh 'make clean'
    }
    stage('buildworld') {
        catchError(buildResult: 'SUCCESS', stageResult: 'FAILURE') {
            echo "Do buildworld for ${arch}"
            sh 'make -j5 buildworld'
        }
    }
    stage('buildkernel') {
        echo "Do buildkernel for ${arch}"
        sh 'make -j5 buildkernel'
    }
    stage('installworld') {
        echo "Do installworld for ${arch}"
        sh 'make -DNO_ROOT -DDB_FROM_SRC installworld DESTDIR=${DESTDIR}'
        sh 'make -DNO_ROOT -DDB_FROM_SRC distribution DESTDIR=${DESTDIR}'
    }
    stage('installkernel') {
        echo "Do installkernel for ${arch}"
        sh 'make -DNO_ROOT -DDB_FROM_SRC installkernel DESTDIR=${DESTDIR}'
    }
    stage('tests-install') {
        echo "Do tests-install for ${arch}"
        sh 'make -DNO_ROOT -DDB_FROM_SRC tests-install DESTDIR=${DESTDIR}'
    }
    stage('tests') {
        def kyuaResults = "${env.WORKSPACE}/kyua-results-${arch}.db"
        def junitResults = "junit-results-${arch}.xml"
        echo "Do tests for ${arch}"
        try {
            sh "rm -f ${kyuaResults} ${junitResults}"
            // A test stuck in the kernel (D state) ignores
            // kyua's SIGKILL and wedges kyua forever, so bound
            // the run and still report whatever finished.
            catchError(buildResult: 'UNSTABLE', stageResult: 'FAILURE') {
                timeout(time: 4, unit: 'HOURS') {
                    sh "kyua test -k \${DESTDIR}/usr/tests/Kyuafile --results-file ${kyuaResults} || true"
                }
            }
            sh "kyua report-junit --output ${junitResults} --results-file ${kyuaResults}"
        } finally {
            junit allowEmptyResults: true, testResults: junitResults
        }
    }
}
