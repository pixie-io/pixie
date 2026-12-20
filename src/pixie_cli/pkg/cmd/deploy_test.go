/*
 * Copyright 2018- The Pixie Authors.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

package cmd

import (
	"context"
	"errors"
	"sync/atomic"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
	v1 "k8s.io/api/core/v1"
	k8serrors "k8s.io/apimachinery/pkg/api/errors"
	metav1 "k8s.io/apimachinery/pkg/apis/meta/v1"
	"k8s.io/apimachinery/pkg/runtime"
	testclient "k8s.io/client-go/kubernetes/fake"
	k8stesting "k8s.io/client-go/testing"

	vztypes "px.dev/pixie/src/operator/apis/px.dev/v1alpha1"
	vzfake "px.dev/pixie/src/operator/client/versioned/fake"
)

func TestDeleteExistingVizierAndWait_WaitsForCRAndLabeledResources(t *testing.T) {
	existingVz := &vztypes.Vizier{
		ObjectMeta: metav1.ObjectMeta{
			Name:      vizierCRName,
			Namespace: "pl",
		},
	}
	vzClient := vzfake.NewSimpleClientset(existingVz)

	var getAttempts atomic.Int32
	vzClient.PrependReactor("get", "viziers", func(action k8stesting.Action) (bool, runtime.Object, error) {
		if getAttempts.Add(1) <= 2 {
			return true, existingVz.DeepCopy(), nil
		}
		return false, nil, nil
	})

	labels := map[string]string{"vizier-name": vizierCRName}
	k8sClient := testclient.NewSimpleClientset(
		&v1.Pod{ObjectMeta: metav1.ObjectMeta{Name: "vizier-cloud-connector-0", Namespace: "pl", Labels: labels}},
		&v1.Secret{ObjectMeta: metav1.ObjectMeta{Name: "pl-cluster-secrets", Namespace: "pl", Labels: labels}},
		&v1.ConfigMap{ObjectMeta: metav1.ObjectMeta{Name: "pl-cloud-config", Namespace: "pl", Labels: labels}},
	)

	var resourcesCleaned atomic.Bool
	go func() {
		time.Sleep(25 * time.Millisecond)
		_ = k8sClient.CoreV1().Pods("pl").Delete(context.Background(), "vizier-cloud-connector-0", metav1.DeleteOptions{})
		_ = k8sClient.CoreV1().Secrets("pl").Delete(context.Background(), "pl-cluster-secrets", metav1.DeleteOptions{})
		_ = k8sClient.CoreV1().ConfigMaps("pl").Delete(context.Background(), "pl-cloud-config", metav1.DeleteOptions{})
		resourcesCleaned.Store(true)
	}()

	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()

	err := deleteExistingVizierAndWait(ctx, k8sClient, vzClient, "pl", 5*time.Millisecond)
	require.NoError(t, err)
	assert.True(t, resourcesCleaned.Load())
	assert.GreaterOrEqual(t, getAttempts.Load(), int32(3))

	_, getErr := vzClient.PxV1alpha1().Viziers("pl").Get(context.Background(), vizierCRName, metav1.GetOptions{})
	assert.True(t, k8serrors.IsNotFound(getErr))
}

func TestDeleteExistingVizierAndWait_MissingCRDOrNoPriorVizier(t *testing.T) {
	t.Run("no prior vizier returns immediately", func(t *testing.T) {
		vzClient := vzfake.NewSimpleClientset()
		k8sClient := testclient.NewSimpleClientset()

		ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
		defer cancel()

		start := time.Now()
		err := deleteExistingVizierAndWait(ctx, k8sClient, vzClient, "pl", 100*time.Millisecond)
		require.NoError(t, err)
		assert.Less(t, time.Since(start), 100*time.Millisecond)
	})

	t.Run("missing CRD error returns immediately without hanging", func(t *testing.T) {
		vzClient := vzfake.NewSimpleClientset()
		vzClient.PrependReactor("delete", "viziers", func(action k8stesting.Action) (bool, runtime.Object, error) {
			return true, nil, errors.New("the server could not find the requested resource")
		})
		k8sClient := testclient.NewSimpleClientset()

		ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
		defer cancel()

		start := time.Now()
		err := deleteExistingVizierAndWait(ctx, k8sClient, vzClient, "pl", 100*time.Millisecond)
		require.NoError(t, err)
		assert.Less(t, time.Since(start), 100*time.Millisecond)
	})
}

func TestDeleteExistingVizierAndWait_BoundedByContextTimeout(t *testing.T) {
	existingVz := &vztypes.Vizier{
		ObjectMeta: metav1.ObjectMeta{
			Name:      vizierCRName,
			Namespace: "pl",
		},
	}
	vzClient := vzfake.NewSimpleClientset(existingVz)
	k8sClient := testclient.NewSimpleClientset(
		&v1.Pod{
			ObjectMeta: metav1.ObjectMeta{
				Name:      "stuck-pod",
				Namespace: "pl",
				Labels:    map[string]string{"vizier-name": vizierCRName},
			},
		},
	)

	ctx, cancel := context.WithTimeout(context.Background(), 40*time.Millisecond)
	defer cancel()

	err := deleteExistingVizierAndWait(ctx, k8sClient, vzClient, "pl", 5*time.Millisecond)
	assert.ErrorIs(t, err, context.DeadlineExceeded)
}
